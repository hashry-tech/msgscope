/* batch: see batch.h. */
#include "batch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agg.h"
#include "buf.h"
#include "fmt.h"
#include "notable.h"
#include "view.h"

#define TAIL_EVERY_NS 1000000000ULL      /* during a tail: one batch a second */
#define HELLO_ROOM    1024               /* bytes kept free for the hello line */

struct batch {
    char            device[65], run[33];
    uint64_t        every_ns, slow_ns;
    int             tail;
    struct agg     *agg;
    struct notable *notable;
    uint64_t        seq;
    uint64_t        start_ns;            /* where the interval began, on the trace clock */
    int             started;
    struct buf      line;                /* scratch: one line */
    struct buf      body;                /* scratch: everything after the hello line */
};

struct batch *batch_new(const char *device, const char *run, unsigned every_s, uint64_t slow_ns)
{
    struct batch *b = calloc(1, sizeof(*b));
    if (b == NULL) return NULL;
    snprintf(b->device, sizeof(b->device), "%s", device);
    snprintf(b->run, sizeof(b->run), "%s", run);
    b->every_ns = (uint64_t)(every_s > 0 ? every_s : 1) * 1000000000ULL;
    b->slow_ns = slow_ns;
    b->agg = agg_new();
    b->notable = notable_new(slow_ns);
    buf_init(&b->line);
    buf_init(&b->body);
    if (b->agg == NULL || b->notable == NULL) { batch_free(b); return NULL; }
    return b;
}

void batch_free(struct batch *b)
{
    if (b == NULL) return;
    agg_free(b->agg);
    notable_free(b->notable);
    buf_free(&b->line);
    buf_free(&b->body);
    free(b);
}

void batch_set_tail(struct batch *b, int on)
{
    b->tail = on != 0;
}

int batch_switch_tail(struct batch *b, int on, uint64_t now_ns)
{
    on = on != 0;
    if (b->tail == on) return 0;
    /* An interval that has run for a while ends first, in the mode it ran in.
     * batch_build() starts the next one at now_ns, and then the switch is free. */
    if (b->started && now_ns > b->start_ns) return 1;
    b->tail = on;
    return 0;
}

uint64_t batch_seq(const struct batch *b)
{
    return b->seq;
}

void batch_add_call(struct batch *b, const struct ms_call *c, const struct names *nm, const struct ms_trace_info *info)
{
    /* The names and words are taken now: when the batch is built, the
     * process may be gone and its name with it. */
    char client[40], server[40], type[32], outcome[32];
    fmt_name(client, sizeof(client), nm, c->cpid);
    fmt_name(server, sizeof(server), nm, c->spid);
    fmt_type(type, sizeof(type), c);
    fmt_outcome(outcome, sizeof(outcome), c);
    agg_add(b->agg, client, server, type, outcome, c->t_end - c->t_send);

    if (notable_wants(b->notable, c, b->tail)) {
        buf_reset(&b->line);
        call_json(&b->line, c, nm, info, 1);
        if (buf_ok(&b->line)) notable_keep(b->notable, c, b->line.p, b->line.len, b->tail);
    }
}

int batch_due(struct batch *b, uint64_t now_ns)
{
    if (!b->started) {                   /* the first event of the trace starts the clock */
        b->started = 1;
        b->start_ns = now_ns;
        return 0;
    }
    return now_ns >= b->start_ns && now_ns - b->start_ns >= (b->tail ? TAIL_EVERY_NS : b->every_ns);
}

/* Appends the scratch line and a newline to the body, if the batch stays under its limit. */
static int add_line(struct batch *b)
{
    if (!buf_ok(&b->line)) return 0;
    if (b->body.len + b->line.len + 1 > BATCH_MAX_BYTES - HELLO_ROOM) return 0;
    buf_append(&b->body, b->line.p, b->line.len);
    buf_append(&b->body, "\n", 1);
    return buf_ok(&b->body);
}

static void sum_rows(struct batch *b)
{
    const struct agg_row *row = NULL;
    size_t n = agg_take(b->agg, &row);
    for (size_t i = 0; i < n; i++) {
        buf_reset(&b->line);
        buf_puts(&b->line, "{\"k\":\"sum\",\"client\":");
        buf_json_string(&b->line, row[i].client);
        buf_puts(&b->line, ",\"server\":");
        buf_json_string(&b->line, row[i].server);
        buf_puts(&b->line, ",\"type\":");
        buf_json_string(&b->line, row[i].type);
        buf_puts(&b->line, ",\"result\":");
        buf_json_string(&b->line, row[i].result);
        buf_printf(&b->line, ",\"n\":%llu,\"total_us\":%llu,\"max_us\":%llu}",
                   (unsigned long long)row[i].n, (unsigned long long)(row[i].total_ns / 1000),
                   (unsigned long long)(row[i].max_ns / 1000));
        add_line(b);
    }
}

/* The calls that have been open for longer than the slow limit: who is stuck right now. */
static void open_rows(struct batch *b, uint64_t now_ns, const struct batch_src *src)
{
    if (src->tr == NULL) return;
    size_t n = tracker_open(src->tr, NULL, 0);
    if (n == 0) return;
    struct ms_open *open = malloc(n * sizeof(*open));
    if (open == NULL) return;
    n = tracker_open(src->tr, open, n);

    size_t listed = 0;
    for (size_t i = 0; i < n && listed < BATCH_MAX_OPEN; i++) {
        uint64_t age = now_ns > open[i].t_send ? now_ns - open[i].t_send : 0;
        if (age < b->slow_ns) continue;
        if (!filter_pass_open(src->self, open[i].cpid, open[i].spid, src->nm)) continue;   /* not msgscope's own */
        char client[40], server[40];
        fmt_name(client, sizeof(client), src->nm, open[i].cpid);
        fmt_name(server, sizeof(server), src->nm, open[i].spid);
        buf_reset(&b->line);
        buf_puts(&b->line, "{\"k\":\"open\",\"client\":");
        buf_json_string(&b->line, client);
        buf_printf(&b->line, ",\"ctid\":%d,\"server\":", open[i].ctid);
        buf_json_string(&b->line, server);
        buf_printf(&b->line, ",\"age_us\":%llu,\"received\":%s}",
                   (unsigned long long)(age / 1000), open[i].received ? "true" : "false");
        if (add_line(b)) listed++;
    }
    free(open);
}

/* The calls sent in full. Returns how many were left out: beyond the limit of notable, or of the batch's size. */
static uint64_t call_lines(struct batch *b)
{
    const char *const *line = NULL;
    uint64_t left_out = 0;
    size_t n = notable_take(b->notable, &line, &left_out);
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(line[i]);
        if (b->body.len + len + 1 > BATCH_MAX_BYTES - HELLO_ROOM) { left_out += n - i; break; }
        buf_append(&b->body, line[i], len);
        buf_append(&b->body, "\n", 1);
    }
    return left_out;
}

char *batch_build(struct batch *b, uint64_t now_ns, const struct batch_src *src, size_t *len)
{
    static const struct batch_src none;
    if (src == NULL) src = &none;
    if (len != NULL) *len = 0;
    if (!b->started) { b->started = 1; b->start_ns = now_ns; }

    /* The body first: the hello line says how much was left out of it. */
    buf_reset(&b->body);
    sum_rows(b);
    uint64_t in_other = agg_calls_in_other(b->agg);
    open_rows(b, now_ns, src);
    uint64_t left_out = call_lines(b);

    const struct ms_counts *counts = src->tr != NULL ? tracker_counts(src->tr) : NULL;
    struct buf out;
    buf_init(&out);
    buf_puts(&out, "{\"k\":\"hello\",\"v\":1,\"device\":");
    buf_json_string(&out, b->device);
    buf_puts(&out, ",\"run\":");
    buf_json_string(&out, b->run);
    buf_printf(&out, ",\"seq\":%llu,\"from_us\":%llu,\"to_us\":%llu,\"release\":",
               (unsigned long long)(b->seq + 1), (unsigned long long)(b->start_ns / 1000), (unsigned long long)(now_ns / 1000));
    buf_json_string(&out, src->info != NULL ? src->info->release : NULL);
    buf_puts(&out, ",\"machine\":");
    buf_json_string(&out, src->info != NULL ? src->info->machine : NULL);
    /* slow_us: this device's limit for "slow". During a tail every call is sent, and the
     * server uses the limit to keep only the slow ones in its history. */
    buf_printf(&out, ",\"lost\":%llu,\"partial\":%llu,\"dropped_batches\":%llu,\"calls_in_other\":%llu,\"calls_left_out\":%llu,\"slow_us\":%llu,\"tail\":%s}\n",
               (unsigned long long)(counts != NULL ? counts->lost : 0), (unsigned long long)(counts != NULL ? counts->partial : 0),
               (unsigned long long)src->dropped_batches, (unsigned long long)in_other, (unsigned long long)left_out,
               (unsigned long long)(b->slow_ns / 1000), b->tail ? "true" : "false");
    if (b->body.len > 0) buf_append(&out, b->body.p, b->body.len);

    /* The interval is over, whether or not its text could be made: a batch
     * that failed for lack of memory still used up its number, so the
     * server sees the gap. */
    b->seq++;
    b->start_ns = now_ns;

    int ok = buf_ok(&out) && buf_ok(&b->body);
    char *text = ok ? buf_take(&out, len) : NULL;
    buf_free(&out);
    return text;
}
