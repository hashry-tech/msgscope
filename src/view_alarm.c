/* view_alarm: how a deadlock is shown. See view.h and deadlock.h. */
#include "view.h"
#include "fmt.h"

#include <string.h>

/* "1.2s", "12.3s": a deadlock is counted in seconds, also below ten. */
static void fmt_seconds(char *out, size_t max, uint64_t ns)
{
    unsigned long long tenths = (ns + 50000000ULL) / 100000000ULL;
    snprintf(out, max, "%llu.%llus", tenths / 10, tenths % 10);
}

static void call_text(char *out, size_t max, const struct ms_open *o, const struct names *nm)
{
    char client[96], server[96];
    fmt_who(client, sizeof(client), nm, o->cpid, o->ctid);
    fmt_who(server, sizeof(server), nm, o->spid, o->received ? o->stid : 0);
    snprintf(out, max, "%s > %s", client, server);
}

void view_alarm_lines(FILE *out, const struct dl_event *ev, const struct names *nm)
{
    static struct buf text;                          /* kept between calls */
    char age[24];

    buf_reset(&text);
    fmt_seconds(age, sizeof(age), ev->lasted_ns);
    if (ev->kind == DL_OVER) {
        buf_printf(&text, "DEADLOCK over after %s\n", age);
    } else {
        size_t all = ev->n_all > ev->n ? ev->n_all : ev->n;
        if (all == 1) buf_printf(&text, "DEADLOCK  1 call can never end by itself (blocked for %s)\n", age);
        else          buf_printf(&text, "DEADLOCK  %zu calls can never end by themselves (blocked for %s)\n", all, age);

        int widest = 0;
        for (size_t i = 0; i < ev->n; i++) {
            char call[200];
            call_text(call, sizeof(call), &ev->calls[i], nm);
            if ((int)strlen(call) > widest) widest = (int)strlen(call);
        }
        for (size_t i = 0; i < ev->n; i++) {
            const struct ms_open *o = &ev->calls[i];
            char call[200], server[64];
            call_text(call, sizeof(call), o, nm);
            if (o->received) {
                buf_printf(&text, "          %-*s  received\n", widest, call);
            } else {
                fmt_name(server, sizeof(server), nm, o->spid);
                buf_printf(&text, "          %-*s  not received: every thread of %s is stuck\n", widest, call, server);
            }
        }
        if (all > ev->n) {
            size_t more = all - ev->n;
            buf_printf(&text, "          ... and %zu more call%s\n", more, more == 1 ? "" : "s");
        }
        buf_puts(&text, "          Only a timeout, a signal or the end of a program can end this.\n");
    }
    if (buf_ok(&text)) fwrite(text.p, 1, text.len, out);
    /* No flush here: the caller flushes once per batch of events. */
}

/*
 * {"event":"deadlock","t":...,"blocked_us":N,"n":N,"calls":[...]}
 *   t           time of day of the alarm
 *   blocked_us  how long nothing could move: since the last of the calls was sent
 *   n           how many calls the deadlock has; calls holds the oldest of them
 *   calls       id, client, server, received, and open_us: how long the call has been open
 *
 * {"event":"deadlock_over","t":...,"lasted_us":N}
 */
void view_alarm_json(FILE *out, const struct dl_event *ev, const struct names *nm, const struct ms_trace_info *info)
{
    static struct buf line;
    char tod[24];

    buf_reset(&line);
    fmt_tod(tod, sizeof(tod), info, ev->now_ns, 1);
    if (ev->kind == DL_OVER) {
        buf_printf(&line, "{\"event\":\"deadlock_over\",\"t\":\"%s\",\"lasted_us\":%llu}\n",
                   tod, (unsigned long long)(ev->lasted_ns / 1000));
    } else {
        size_t all = ev->n_all > ev->n ? ev->n_all : ev->n;
        buf_printf(&line, "{\"event\":\"deadlock\",\"t\":\"%s\",\"blocked_us\":%llu,\"n\":%zu,\"calls\":[",
                   tod, (unsigned long long)(ev->lasted_ns / 1000), all);
        for (size_t i = 0; i < ev->n; i++) {
            const struct ms_open *o = &ev->calls[i];
            uint64_t open_ns = ev->now_ns > o->t_send ? ev->now_ns - o->t_send : 0;
            buf_printf(&line, "%s{\"id\":%llu,", i > 0 ? "," : "", (unsigned long long)o->id);
            json_side(&line, "client", nm, o->cpid, o->ctid);
            buf_puts(&line, ",");
            json_side(&line, "server", nm, o->spid, o->received ? o->stid : 0);
            buf_printf(&line, ",\"received\":%s,\"open_us\":%llu}", o->received ? "true" : "false",
                       (unsigned long long)(open_ns / 1000));
        }
        buf_puts(&line, "]}\n");
    }
    if (buf_ok(&line)) fwrite(line.p, 1, line.len, out);
}

void view_alarm_path(char *out, size_t max, const struct dl_event *ev, const struct names *nm)
{
    struct buf b;
    char       who[96];
    char       used[DEADLOCK_MAX_CALLS] = { 0 };
    size_t     n = ev->n < DEADLOCK_MAX_CALLS ? ev->n : DEADLOCK_MAX_CALLS, on_path = 0;

    if (max == 0) return;
    out[0] = '\0';
    if (n == 0) return;
    buf_init(&b);

    /* From the oldest call on: its client, then the server it waits on, then
     * the server that one's thread waits on, until a call comes round again. */
    size_t at = 0;
    fmt_who(who, sizeof(who), nm, ev->calls[0].cpid, ev->calls[0].ctid);
    buf_puts(&b, who);
    for (;;) {
        const struct ms_open *o = &ev->calls[at];
        used[at] = 1;
        on_path++;
        fmt_who(who, sizeof(who), nm, o->spid, o->received ? o->stid : 0);
        buf_printf(&b, " > %s", who);

        size_t next = n;
        for (size_t i = 0; i < n && next == n; i++) {
            if (used[i] || ev->calls[i].cpid != o->spid) continue;
            if (o->received && ev->calls[i].ctid != o->stid) continue;   /* the thread that holds the message */
            next = i;
        }
        if (next == n) break;
        at = next;
    }
    size_t all = ev->n_all > ev->n ? ev->n_all : ev->n;
    if (all > on_path) buf_printf(&b, " +%zu more", all - on_path);
    snprintf(out, max, "%s", buf_ok(&b) ? buf_text(&b) : "");
    buf_free(&b);
}
