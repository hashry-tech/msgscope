/* view_lines: one line per finished call. See view.h. */
#include "view.h"
#include "fmt.h"

#define WHO_WIDTH 19   /* the CLIENT and SERVER columns; the same number is in the two format strings below */

/* TIME is when the call ended, so the lines are in time order. */
void view_lines_header(FILE *out)
{
    fprintf(out, "%-12s  %-19s  %-19s  %-13s  %8s  %8s  %8s  %s\n",
            "TIME", "CLIENT", "SERVER", "TYPE", "WAIT", "SERVICE", "TOTAL", "RESULT");
    fflush(out);
}

/*
 * TYPE    what kind of message the call was: "read", "open", "0x200" for a
 *         program's own type, "-" when the trace does not say
 * RESULT  what the client got back: "ok" or the QNX error name. When the
 *         trace does not say: how the call ended, "reply", "status" or
 *         "unblocked".
 */

void view_lines_call(FILE *out, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info)
{
    char tod[24], client[64], server[64], type[32], wait[16] = "-", service[16] = "-", total[16], outcome[32];

    fmt_tod(tod, sizeof(tod), info, c->t_end, 1);
    fmt_who_fit(client, sizeof(client), nm, c->cpid, c->ctid, WHO_WIDTH);   /* a long name is cut; the thread id never is */
    fmt_who_fit(server, sizeof(server), nm, c->spid, c->stid, WHO_WIDTH);
    fmt_type(type, sizeof(type), c);
    fmt_outcome(outcome, sizeof(outcome), c);
    if (c->t_recv != 0) {
        fmt_dur(wait, sizeof(wait), c->t_recv - c->t_send);            /* send to receive */
        if (c->result != MS_UNBLOCKED)
            fmt_dur(service, sizeof(service), c->t_end - c->t_recv);    /* receive to reply */
    }
    fmt_dur(total, sizeof(total), c->t_end - c->t_send);

    fprintf(out, "%-12s  %-19.19s  %-19.19s  %-13.13s  %8s  %8s  %8s  %s\n",
            tod, client, server, type, wait, service, total, outcome);
    /* No flush here. The caller flushes once per batch of events (see
     * source_on_batch): a write per line would make the reader of our output
     * cause a new line for every line it reads. */
}
