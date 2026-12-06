/*
 * decoder: reads a QNX kernel trace stream and hands out ms_event values.
 *
 * Plain C, no QNX header: it runs on the target and on a laptop. The stream
 * is what `tracelogger -f -` writes, or the content of a .kev file. The
 * layout was measured on QNX 8.0.0 and is written down in
 * docs/day-one-tests.md. QNX's own libtraceparser cannot read a live stream.
 *
 * The stream holds whole buffers per CPU, so it is not in time order. The
 * decoder merges the CPUs by time before it hands events out. An event is
 * handed out once every other CPU has logged something later, so events
 * reach the callback about as late as tracelogger's flush period (1 second
 * with -D 1).
 */
#ifndef MSGSCOPE_DECODER_H
#define MSGSCOPE_DECODER_H

#include "tracker.h"

struct ms_trace_info {
    int      ver_major, ver_minor;   /* trace format version: 2.01 on QNX 8.0.0 */
    uint64_t cycles_per_sec;
    int      cpus;
    int      boot_tod_s;             /* time of day the system booted, in seconds; -1 if not known */
    char     release[32];            /* "8.0.0" */
    char     machine[32];            /* "x86pc" */
};

struct decoder;

struct decoder *decoder_new(ms_event_cb cb, void *user);
void            decoder_free(struct decoder *d);

/* Takes the next bytes of the stream, in any chunk size. Returns 0, or -1
 * when the stream is not one the decoder knows; decoder_error() says why. */
int             decoder_feed(struct decoder *d, const void *data, size_t len);

/* The stream has ended: hand out every event still held back. */
void            decoder_finish(struct decoder *d);

const char     *decoder_error(const struct decoder *d);          /* NULL when there is none */
const struct ms_trace_info *decoder_info(const struct decoder *d); /* NULL until the header is read */

/* ms_event.t_ns counts from the boot of the traced system. */

#endif
