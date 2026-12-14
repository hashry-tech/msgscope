/*
 * chain: turns finished calls into trees.
 *
 * The tracker hands out each call alone, at its end. A call made inside
 * another ends before the call it was made inside, so a tree comes out
 * bottom first. This part keeps the inner calls until their top call ends,
 * and then hands out the whole tree, the top call first.
 *
 * It never waits for a top call that will not come:
 *
 *   late    the top call had already ended when this call ended
 *   orphan  the top call is gone without ending: events were dropped
 *   early   the call was kept for CHAIN_KEEP_NS, or CHAIN_MAX calls were
 *           kept, or the trace ended. Its top call is still open.
 *
 * Such a call is handed out alone. Every call is handed out once.
 *
 * Plain C, no QNX header. Checked in docs/models/Chains.tla (PrintedOnce,
 * NoLostPrint, KeptIsInsideAnother).
 */
#ifndef MSGSCOPE_CHAIN_H
#define MSGSCOPE_CHAIN_H

#include "tracker.h"

#define CHAIN_KEEP_NS 5000000000ULL    /* a call is kept this long for its top call, on the trace clock */
#define CHAIN_MAX     4096             /* calls kept at once */

enum chain_mark { CHAIN_TREE, CHAIN_LATE, CHAIN_ORPHAN, CHAIN_EARLY };

/* One call of a tree. inner_ns is the total time of the calls made directly
 * inside it, also of those that were handed out before it as early. */
struct chain_node {
    struct ms_call call;
    uint64_t       inner_ns;
};

/*
 * CHAIN_TREE  node[0] is the top call. The others follow so that every call
 *             comes after the call it was made inside, and calls made inside
 *             the same call are in the order they began. A call whose parent
 *             is not in the tree (it went out early) comes after those.
 * the others  n is 1: one call, alone.
 *
 * node is valid only inside the callback.
 */
typedef void (*chain_cb)(const struct chain_node *node, size_t n, enum chain_mark mark, void *user);

struct chain;

struct chain *chain_new(chain_cb cb, void *user);
void          chain_free(struct chain *ch);

/* A call the tracker handed out. */
void          chain_add(struct chain *ch, const struct ms_call *c);

/* Looks at the kept calls: orphans and calls kept too long go out. tr says
 * which top calls are still open, now_ns is the trace clock. */
void          chain_sweep(struct chain *ch, const struct tracker *tr, uint64_t now_ns);

/* The trace ended: every kept call goes out, as early. */
void          chain_flush(struct chain *ch);

/* How many calls are kept right now. */
size_t        chain_kept(const struct chain *ch);

#endif
