/* args: msgscope's command-line flags. Plain C, no QNX header. */
#ifndef MSGSCOPE_ARGS_H
#define MSGSCOPE_ARGS_H

#include <stddef.h>

enum ms_view { VIEW_LINES, VIEW_TABLE, VIEW_JSON, VIEW_CHAINS };

struct ms_args {
    enum ms_view view;        /* the lines view unless --table, --json or --chains */
    int          pid;         /* --pid N; 0 when not given */
    const char  *name;        /* --name TEXT; NULL when not given */
    long long    min_us;      /* --min-us N; 0 when not given */
    const char  *read_file;   /* --read FILE; NULL for a live run */
    int          help;        /* --help */
    int          no_types;    /* --no-types: do not ask the kernel for the send events, and ignore any in a file */

    /* sending to a fleet server (docs/wire-format.md) */
    const char  *push_url;      /* --push URL; NULL: send nothing */
    const char  *device;        /* --device NAME; NULL: the hostname */
    long long    push_every_s;  /* --push-every S: seconds per summary. 10 when not given. */
    long long    push_slow_ms;  /* --push-slow-ms N: from this total time on, a call is sent in full. 10 when not given. */
    int          quiet;         /* --quiet: print no calls */
};

/* Reads the flags into out. Returns 0, or -1 with one line in err that says what is wrong. */
int args_parse(int argc, char **argv, struct ms_args *out, char *err, size_t errmax);

/* The table redraws a screen, so a live table needs a terminal. A replay
 * draws the table once at the end, which is fine in a pipe too. 0, or -1 with a line in err. */
int args_check_output(const struct ms_args *a, int stdout_is_terminal, char *err, size_t errmax);

const char *args_usage(void);

#endif
