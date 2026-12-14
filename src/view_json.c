/* view_json: one JSON object per finished call, one per line. See view.h. */
#include "view.h"
#include "fmt.h"
#include "msgnames.h"

void json_side(struct buf *b, const char *key, const struct names *nm, int pid, int tid)
{
    buf_printf(b, "\"%s\":{\"pid\":%d,\"tid\":", key, pid);
    if (tid != 0) buf_printf(b, "%d", tid);
    else          buf_puts(b, "null");
    buf_puts(b, ",\"name\":");
    buf_json_string(b, nm != NULL ? names_get(nm, pid) : NULL);
    buf_puts(b, "}");
}

/*
 * t        time of day the call ended
 * end_us   the same moment in microseconds since the traced system booted
 * wait_us, service_us are null when the server never received the message;
 * service_us is null too when no reply came.
 * result   how the call ended on the server's side: reply, status, unblocked
 * type     the QNX name of the message type ("_IO_WRITE"), null when it has none
 * type_id  the type as a number; null when the trace does not say
 * ok       true when MsgSend returned with no error, false when it failed,
 *          null when the trace does not say
 * status   the value MsgSend returned, when ok
 * errno, error   the error number and its QNX name, when not ok
 * id       the call's number in this run of msgscope, from 1
 * parent   the id of the call it was made inside; null for a top call
 * root     the id of the top call of its chain; its own id for a top call
 * guess    true when msgscope is not sure of the parent
 * handed   true when another thread answered the call than the one that
 *          received it: the calls made inside it are then guesses too
 *
 * For a batch (docs/wire-format.md): k is "call", and show_type and
 * show_result are the words the lines view prints under TYPE and RESULT, so
 * that the fleet server needs no table of names.
 */
void call_json(struct buf *b, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info, int for_batch)
{
    char tod[24];
    fmt_tod(tod, sizeof(tod), info, c->t_end, 1);

    buf_puts(b, for_batch ? "{\"k\":\"call\"," : "{");
    buf_printf(b, "\"t\":\"%s\",\"end_us\":%llu,", tod, (unsigned long long)(c->t_end / 1000));
    json_side(b, "client", nm, c->cpid, c->ctid);
    buf_puts(b, ",");
    json_side(b, "server", nm, c->spid, c->stid);

    if (c->t_recv != 0) buf_printf(b, ",\"wait_us\":%llu", (unsigned long long)((c->t_recv - c->t_send) / 1000));
    else                buf_puts(b, ",\"wait_us\":null");
    if (c->t_recv != 0 && c->result != MS_UNBLOCKED)
        buf_printf(b, ",\"service_us\":%llu", (unsigned long long)((c->t_end - c->t_recv) / 1000));
    else
        buf_puts(b, ",\"service_us\":null");
    buf_printf(b, ",\"total_us\":%llu,\"result\":\"%s\"",
               (unsigned long long)((c->t_end - c->t_send) / 1000), fmt_result(c->result));

    /* What the call was: known when the entry of MsgSend was in the trace. */
    buf_puts(b, ",\"type\":");
    buf_json_string(b, c->has_type ? msg_type_name(c->mtype, c->msub) : NULL);
    if (c->has_type) buf_printf(b, ",\"type_id\":%u", c->mtype);
    else             buf_puts(b, ",\"type_id\":null");

    /* What MsgSend returned: known when its exit was in the trace. */
    if (!c->has_code) {
        buf_puts(b, ",\"ok\":null,\"status\":null,\"errno\":null,\"error\":null");
    } else if (c->err == 0) {
        buf_printf(b, ",\"ok\":true,\"status\":%lld,\"errno\":null,\"error\":null", (long long)c->status);
    } else {
        buf_printf(b, ",\"ok\":false,\"status\":null,\"errno\":%d,\"error\":", c->err);
        buf_json_string(b, msg_errno_name(c->err));
    }

    /* Where the call stands in its chain. A reader builds the tree from these alone. */
    buf_printf(b, ",\"id\":%llu,\"parent\":", (unsigned long long)c->id);
    if (c->parent_id != 0) buf_printf(b, "%llu", (unsigned long long)c->parent_id);
    else                   buf_puts(b, "null");
    buf_printf(b, ",\"root\":%llu,\"guess\":%s,\"handed\":%s", (unsigned long long)c->root_id,
               c->guess ? "true" : "false", c->handed ? "true" : "false");

    if (for_batch) {
        char type[32], outcome[32];
        fmt_type(type, sizeof(type), c);
        fmt_outcome(outcome, sizeof(outcome), c);
        buf_puts(b, ",\"show_type\":");
        buf_json_string(b, type);
        buf_puts(b, ",\"show_result\":");
        buf_json_string(b, outcome);
    }
    buf_puts(b, "}");
}

void view_json_call(FILE *out, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info)
{
    static struct buf line;                       /* kept between calls: one line is built at a time */

    buf_reset(&line);
    call_json(&line, c, nm, info, 0);
    buf_puts(&line, "\n");
    if (buf_ok(&line)) fwrite(line.p, 1, line.len, out);
    /* No flush here: the caller flushes once per batch of events. */
}
