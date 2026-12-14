/*
 * batch: what a device sends to the fleet server in one request.
 *
 * The format is in docs/wire-format.md: JSON lines. A hello line, then the
 * summary rows of the interval (agg), the calls that are blocked right now,
 * and the calls sent in full (notable).
 *
 * An interval ends by the trace's own clock, not the wall clock. So a
 * recorded trace gives the same batches every time it is replayed, and a
 * replay can act as a device. Plain C, no QNX header.
 */
#ifndef MSGSCOPE_BATCH_H
#define MSGSCOPE_BATCH_H

#include "deadlock.h"
#include "decoder.h"
#include "filter.h"

#define BATCH_MAX_BYTES 1000000     /* the server takes 1 MB (1048576): stay under it */
#define BATCH_MAX_OPEN  100         /* blocked calls listed per batch */

/* What a batch is built from, besides the calls it was given. Any pointer may be NULL. */
struct batch_src {
    const struct tracker       *tr;      /* for the calls blocked right now */
    const struct names         *nm;
    const struct ms_trace_info *info;    /* for the system's release and machine */
    const struct filter        *self;    /* hides msgscope's own blocked calls; only self_pid and child_pid are used */
    uint64_t                    dropped_batches;
    const struct deadlock      *dl;      /* says which blocked calls are in a deadlock; NULL: none is marked */
};

struct batch;

/* device: the name to report. run: this start of msgscope. every_s: seconds per
 * interval. slow_ns: from this total time on, a call is sent in full. */
struct batch *batch_new(const char *device, const char *run, unsigned every_s, uint64_t slow_ns);
void          batch_free(struct batch *b);

/*
 * One finished call. The caller has already left out msgscope's own.
 *
 * Every call is counted in the summary at once. A call sent in full waits
 * for its tree: when the top call ends and one call of the tree is slow or
 * got no reply, the whole tree is sent, so the server can show the chain. A
 * tree of more than NOTABLE_TREE_MAX calls keeps its slowest. A call whose
 * top call does not end is judged alone, five seconds later at most. During
 * a tail each call is sent the moment it ends.
 */
void batch_add_call(struct batch *b, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info);

/* Is the interval over at trace time now_ns? The first call only starts the clock. */
int batch_due(struct batch *b, uint64_t now_ns);

/* Ends the interval at now_ns and gives the text of its batch: the caller
 * frees it. The next interval starts at now_ns. NULL when memory ran out. */
char *batch_build(struct batch *b, uint64_t now_ns, const struct batch_src *src, size_t *len);

/* The trace has ended: calls that still wait for their top call are judged
 * now, each alone. Call it before the last batch_build(). */
void batch_end(struct batch *b);

/* Tail mode: the interval is one second, and every call is sent in full. */
void batch_set_tail(struct batch *b, int on);

/*
 * Asks for tail mode on or off at trace time now_ns. A batch marked "tail"
 * holds every call of its time span, so an interval must not mix the two
 * modes. Returns 1 when the interval that runs has to end first: build it
 * with batch_build(b, now_ns, ...) and ask again. Returns 0 when the mode is
 * what was asked for.
 */
int batch_switch_tail(struct batch *b, int on, uint64_t now_ns);

/* The number of the last batch built. 0 before the first. */
uint64_t batch_seq(const struct batch *b);

#endif
