/* fmt: how the views write times, durations, names and counts. Plain C, no QNX header. */
#ifndef MSGSCOPE_FMT_H
#define MSGSCOPE_FMT_H

#include "decoder.h"
#include "names.h"

/* "15us" below a millisecond, "51.3ms" below ten seconds, "12.3s" above. At most 8 characters. */
void fmt_dur(char *out, size_t max, uint64_t ns);

/* The time of day of a trace time: "00:39:43.812", or "00:39:43" with millis 0. Trace times count
 * from boot, and the header says when the system booted. With no header: seconds since boot. */
void fmt_tod(char *out, size_t max, const struct ms_trace_info *info, uint64_t t_ns, int millis);

/* The process name, or "pid 1234" when it is not known. */
void fmt_name(char *out, size_t max, const struct names *nm, int pid);

/* "demo_client/1": the name and the thread. tid 0 leaves the thread out. */
void fmt_who(char *out, size_t max, const struct names *nm, int pid, int tid);

/* The same, made to fit a column of `width` characters. When it is too long the NAME is
 * cut and the thread id is kept: "procnto-smp-instr/16" in 19 characters is
 * "procnto-smp-inst/16", never "procnto-smp-instr/1", which would name another thread. */
void fmt_who_fit(char *out, size_t max, const struct names *nm, int pid, int tid, int width);

/* 1204 as "1,204". */
void fmt_count(char *out, size_t max, uint64_t n);

const char *fmt_result(enum ms_result r);   /* "reply", "status", "unblocked" */

/* What kind of message the call was: "read", "open", "mem_map". A type with no QNX name is
 * written as a number, "0x200". "-" when the call's type is not known. */
void fmt_type(char *out, size_t max, const struct ms_call *c);

/* What the client got back: "ok", or the QNX error name such as "ETIMEDOUT" ("errno 999" for
 * a number with no name). When that is not known, the word from fmt_result(). */
void fmt_outcome(char *out, size_t max, const struct ms_call *c);

#endif
