/* filter: see filter.h. */
#include "filter.h"

#include <string.h>

static int name_has(const struct names *nm, int pid, const char *text)
{
    const char *n = nm != NULL ? names_get(nm, pid) : NULL;
    return n != NULL && strstr(n, text) != NULL;
}

int filter_pass_open(const struct filter *f, int cpid, int spid, const struct names *nm)
{
    if (f == NULL) return 1;
    /* msgscope and its tracelogger talk to the terminal and the kernel all
     * the time. Showing that would bury everything else. */
    if (f->self_pid != 0 && (cpid == f->self_pid || spid == f->self_pid)) return 0;
    if (f->child_pid != 0 && (cpid == f->child_pid || spid == f->child_pid)) return 0;
    if (f->pid != 0 && cpid != f->pid && spid != f->pid) return 0;
    if (f->name != NULL && !name_has(nm, cpid, f->name) && !name_has(nm, spid, f->name)) return 0;
    return 1;
}

int filter_pass(const struct filter *f, const struct ms_call *c, const struct names *nm)
{
    if (f == NULL) return 1;
    if (!filter_pass_open(f, c->cpid, c->spid, nm)) return 0;
    if (c->t_end - c->t_send < f->min_ns) return 0;
    return 1;
}
