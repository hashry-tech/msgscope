/* filter: which calls the views get. Plain C, no QNX header. */
#ifndef MSGSCOPE_FILTER_H
#define MSGSCOPE_FILTER_H

#include "names.h"

struct filter {
    int         self_pid, child_pid;   /* msgscope and its tracelogger: always hidden. 0 = not set. */
    int         pid;                   /* --pid: only calls to or from this process. 0 = not set. */
    const char *name;                  /* --name: only calls where a side's name contains this. NULL = not set. */
    uint64_t    min_ns;                /* --min-us: only calls that took at least this long. */
};

/* 1 when the call should be shown. A NULL filter shows everything. */
int filter_pass(const struct filter *f, const struct ms_call *c, const struct names *nm);

/* The same for a call that is still open: there is no duration yet, so min_ns is not used. */
int filter_pass_open(const struct filter *f, int cpid, int spid, const struct names *nm);

#endif
