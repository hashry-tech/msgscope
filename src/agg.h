/*
 * agg: the calls of one interval, added up.
 *
 * One row per client name, server name, type and result, where type and
 * result are the words the lines view prints ("write", "ok", "ETIMEDOUT").
 * A row has a count, the total time and the longest time. The fleet server
 * gets these rows, not every call.
 *
 * There are at most AGG_MAX_ROWS rows. Calls beyond that are counted in one
 * more row, named "(other)". Plain C, no QNX header.
 */
#ifndef MSGSCOPE_AGG_H
#define MSGSCOPE_AGG_H

#include <stddef.h>
#include <stdint.h>

#define AGG_MAX_ROWS 1000
#define AGG_OTHER    "(other)"

struct agg_row {
    const char *client, *server, *type, *result;
    uint64_t    n, total_ns, max_ns;
};

struct agg;

struct agg *agg_new(void);
void        agg_free(struct agg *a);

/* One finished call. Names longer than a row holds are cut. */
void agg_add(struct agg *a, const char *client, const char *server, const char *type, const char *result, uint64_t total_ns);

/* Hands out the rows of the interval, in the order they first came up, with
 * "(other)" last, and ends the interval: the next agg_add() starts an empty
 * one. *rows is valid until then. Returns how many rows there are. */
size_t agg_take(struct agg *a, const struct agg_row **rows);

/* How many calls of the interval that agg_take() last handed out went to "(other)". */
uint64_t agg_calls_in_other(const struct agg *a);

#endif
