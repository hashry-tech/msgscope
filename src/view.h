/*
 * view: the four ways msgscope shows calls, and how it shows a deadlock.
 *
 *   lines   one line per finished call. The default. Can be piped to grep.
 *   table   a live table, one row per pair of programs, redrawn once a second.
 *   json    one JSON object per finished call, one per line.
 *   chains  one tree per top call: the calls made inside it, and where the
 *           time went.
 *
 * Plain C, no QNX header. Each view writes to the stream it is given.
 */
#ifndef MSGSCOPE_VIEW_H
#define MSGSCOPE_VIEW_H

#include <stdio.h>

#include "buf.h"
#include "chain.h"
#include "deadlock.h"
#include "decoder.h"
#include "stats.h"

/* ---- lines (view_lines.c) */
void view_lines_header(FILE *out);
void view_lines_call(FILE *out, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info);

/* ---- json (view_json.c) */
void view_json_call(FILE *out, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info);

/* The JSON object of one call, appended to b with no newline: the line
 * view_json_call() prints. With for_batch set it is a "call" line of the
 * wire format (docs/wire-format.md): "k":"call" comes first, and show_type
 * and show_result, the words the lines view prints, come last. */
void call_json(struct buf *b, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info, int for_batch);

/* One side of a call as JSON, appended to b: "key":{"pid":N,"tid":N,"name":"..."}.
 * tid 0 gives null, and so does a process with no known name. */
void json_side(struct buf *b, const char *key, const struct names *nm, int pid, int tid);

/* ---- table (view_table.c) */
struct view_table {
    struct stats               *stats;
    const struct tracker       *tracker;
    const struct names         *names;
    const struct ms_trace_info *info;      /* NULL until the trace header is read */
    const struct filter        *filter;
    const struct deadlock      *deadlock;  /* NULL: no line for deadlocks */
    int                         width;     /* the screen's width, for that line. 0: it is not cut. */
};

/* Draws the whole table: a top line, a header, and at most max_rows rows.
 * With ansi set it first moves the cursor home and clears the screen.
 * While a deadlock is on, one line under the top line names its calls (at
 * most VIEW_TABLE_ALARMS such lines). */
#define VIEW_TABLE_ALARMS 3
void view_table_draw(FILE *out, const struct view_table *v, int max_rows, int ansi);

/* ---- chains (view_chains.c) */
void view_chains_header(FILE *out);

/*
 * One tree, as chain.h hands it out, or one call alone with the word why
 * ("late", "orphan", "early").
 *
 * CALL    "client/tid > server/tid", two spaces further in per level. A "?"
 *         in front: msgscope is not sure this call was made inside the one
 *         above it.
 * TOTAL   the call's time, send to reply
 * OWN     TOTAL less the calls made directly inside it: the time the server
 *         thread did not spend waiting on others
 * then    OWN as a share of the top call's TOTAL, on a tree of two calls or
 *         more. The line with the largest OWN ends in "<".
 *
 * One write per tree, and no flush: the caller flushes once per batch of events.
 */
void view_chains_tree(FILE *out, const struct chain_node *node, size_t n, enum chain_mark mark,
                      const struct names *nm, const struct ms_trace_info *info);

/* ---- the deadlock alarm (view_alarm.c) */

/* The alarm as text, for the lines view and the chains view: a block that
 * names each call for DL_ALARM, one line for DL_OVER. */
void view_alarm_lines(FILE *out, const struct dl_event *ev, const struct names *nm);

/* The same as one JSON object on one line: {"event":"deadlock",...} or
 * {"event":"deadlock_over",...}. A call line never has the key "event". */
void view_alarm_json(FILE *out, const struct dl_event *ev, const struct names *nm, const struct ms_trace_info *info);

/* The knot as one path, for the table: "a/1 > b/1 > c/1 > b". It starts at
 * the oldest call and follows who waits on whom. Calls that are not on the
 * path are counted at the end: " +2 more". */
void view_alarm_path(char *out, size_t max, const struct dl_event *ev, const struct names *nm);

#endif
