/* names: remembers the name of each process, by pid. Plain C, no QNX header. */
#ifndef MSGSCOPE_NAMES_H
#define MSGSCOPE_NAMES_H

#include "tracker.h"

struct names;

struct names *names_new(void);
void          names_free(struct names *n);

/* Keeps the last part of the path: "./demo_server" and "/proc/boot/pipe" become "demo_server" and "pipe". */
void          names_set(struct names *n, int pid, const char *path);
const char   *names_get(const struct names *n, int pid);     /* NULL when the pid is not known */
void          names_forget(struct names *n, int pid);

/* Takes what it needs from a trace event: MS_PROC_NAME, MS_PROC_GONE, and MS_PROC_NEW
 * (a new process goes by its parent's name until it gets one of its own). */
void          names_feed(struct names *n, const struct ms_event *ev);

#endif
