/*
 * view: the three ways msgscope shows calls.
 *
 *   lines   one line per finished call. The default. Can be piped to grep.
 *   table   a live table, one row per pair of programs, redrawn once a second.
 *   json    one JSON object per finished call, one per line.
 *
 * Plain C, no QNX header. Each view writes to the stream it is given.
 */
#ifndef MSGSCOPE_VIEW_H
#define MSGSCOPE_VIEW_H

#include <stdio.h>

#include "buf.h"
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

/* ---- table (view_table.c) */
struct view_table {
    struct stats               *stats;
    const struct tracker       *tracker;
    const struct names         *names;
    const struct ms_trace_info *info;      /* NULL until the trace header is read */
    const struct filter        *filter;
};

/* Draws the whole table: a top line, a header, and at most max_rows rows.
 * With ansi set it first moves the cursor home and clears the screen. */
void view_table_draw(FILE *out, const struct view_table *v, int max_rows, int ansi);

#endif
