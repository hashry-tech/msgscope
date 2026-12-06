/*
 * source: where the trace stream comes from.
 *
 * Live: it starts `tracelogger -f -` as a child and reads the child's output
 * through a pipe. Replay: it reads a .kev file. Either way the bytes go to
 * the decoder, and the caller gets ms_event values.
 *
 * A pipe, not a FIFO: a read on a pipe ends when the child is gone, so a
 * tracelogger that cannot start is noticed at once.
 * And tracelogger exits by itself when its reader is gone, so nothing is
 * left behind if msgscope is killed.
 *
 * There is one source per program. POSIX only: it also builds on a laptop.
 */
#ifndef MSGSCOPE_SOURCE_H
#define MSGSCOPE_SOURCE_H

#include "decoder.h"

struct source_opts {
    const char        *read_file;          /* replay this .kev file. NULL: a live run. */
    const char *const *tracelogger_argv;   /* the command for a live run. NULL: the real tracelogger. */
    void (*on_header)(void);               /* called once when a live stream's header is in. NULL: nothing. */
};

/* Live: makes the pipe and starts the child. Replay: opens the file. 0, or -1 with source_error(). */
int  source_start(const struct source_opts *opts);

/* Reads the stream and calls cb once per event, in time order. Returns when
 * the stream ends: 0, or -1 with source_error(). */
int  source_run(ms_event_cb cb, void *user);

/*
 * Sets a function that source_run calls after each chunk of the stream has
 * been decoded: the moment to write out what the events produced.
 *
 * Why it matters: whatever reads msgscope's output (a pipe to grep, the SSH
 * server) makes message calls to read it, and those calls show up in the
 * trace. With one write per line, each line causes a call, which causes a
 * line, with no end. With one write per chunk, a second's worth of lines
 * costs the reader a handful of calls, and it dies down.
 */
void source_on_batch(void (*fn)(void *user), void *user);

/* Makes source_run return soon. Safe to call from a signal handler. */
void source_interrupt(void);

/* Ends the child, waits for it, and closes the stream. Safe to call twice. */
void source_stop(void);

const char *source_error(void);                       /* NULL when there is none */
const struct ms_trace_info *source_info(void);        /* NULL until the stream's header is read */
int  source_child_pid(void);                          /* the tracelogger child; 0 when there is none */

#endif
