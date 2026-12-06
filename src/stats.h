/*
 * stats: the rows of the table view. One row per pair of client program and
 * server program, by name, so a client that is started again keeps its row.
 * Plain C, no QNX header.
 */
#ifndef MSGSCOPE_STATS_H
#define MSGSCOPE_STATS_H

#include "filter.h"

struct stats_row {
    const char *client, *server;       /* valid until the next call into stats */
    uint64_t    calls, unblocked;      /* finished calls; how many of them got no reply */
    uint64_t    total_ns, max_ns;      /* the sum and the worst of their total times */
    unsigned    blocked;               /* calls open right now */
    uint64_t    oldest_ns;             /* how long the oldest of those has been open */
};

struct stats;

struct stats *stats_new(void);
void          stats_free(struct stats *st);

/* Counts a finished call. The names are copied: the process may be gone by the next redraw. */
void          stats_add(struct stats *st, const char *client, const char *server, const struct ms_call *c);

/*
 * Fills out with up to max rows, the worst first: by the longest time, where
 * a call that is open now counts with its age. The calls open right now come
 * from the tracker; the filter hides msgscope's own. Returns the number of
 * rows there are in all.
 */
size_t        stats_rows(struct stats *st, const struct tracker *tr, const struct names *nm,
                         const struct filter *f, struct stats_row *out, size_t max);

uint64_t      stats_calls(const struct stats *st);   /* finished calls counted so far */

#endif
