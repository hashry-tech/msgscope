/* batch: see batch.h. */
#include "batch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agg.h"
#include "buf.h"
#include "chain.h"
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
    struct chain   *chain;               /* the calls that wait for their top call, to be sent as a tree */
    const struct names         *nm;      /* what batch_add_call() was last given: a tree's lines are made with them */
    const struct ms_trace_info *info;
    uint64_t        seq;
    uint64_t        start_ns;            /* where the interval began, on the trace clock */
    int             started;
    struct buf      line;                /* scratch: one line */
    struct buf      body;                /* scratch: everything after the hello line */
};

static void on_tree(const struct chain_node *node, size_t n, enum chain_mark mark, void *user);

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
    b->chain = chain_new(on_tree, b);
    buf_init(&b->line);
    buf_init(&b->body);
    if (b->agg == NULL || b->notable == NULL || b->chain == NULL) { batch_free(b); return NULL; }
    return b;
}

void batch_free(struct batch *b)
{
    if (b == NULL) return;
    agg_free(b->agg);
    notable_free(b->notable);
    chain_free(b->chain);
    buf_free(&b->line);
    buf_free(&b->body);
    free(b);
}

void batch_set_tail(struct batch *b, int on)
{
    /* A tail sends each call the moment it ends. What waited for its top call until now is
     * judged first, each call alone, by the rule for a normal batch. */
    if (on && !b->tail) chain_flush(b->chain);
    b->tail = on != 0;
}

void batch_end(struct batch *b)
{
    chain_flush(b->chain);
}

int batch_switch_tail(struct batch *b, int on, uint64_t now_ns)
{
    on = on != 0;
    if (b->tail == on) return 0;
    if (on) chain_flush(b->chain);       /* as in batch_set_tail(); the lines go into the interval that ends now */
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

/* One call, judged alone: sent in full when it was slow or got no reply, and during a tail. */
static void keep_alone(struct batch *b, const struct ms_call *c)
{
    if (!notable_wants(b->notable, c, b->tail)) return;
    buf_reset(&b->line);
    call_json(&b->line, c, b->nm, b->info, 1);
    if (buf_ok(&b->line)) notable_keep(b->notable, c, b->line.p, b->line.len, b->tail);
}

static int by_total_desc(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x > y ? -1 : x < y;
}

/*
 * The chain hands out a whole tree, or one call alone (its top call ended
 * before it, or will not end). A tree is sent when one of its calls is slow
 * or got no reply: then all of it goes, so the server can show the chain.
 *
 * The lines are made here, when the top call ends. A program that ended
 * between a call inside and its top call has no name by then: its line says
 * "name":null. The summary rows have every name: they are fed call by call.
 */
static void on_tree(const struct chain_node *node, size_t n, enum chain_mark mark, void *user)
{
    struct batch *b = user;
    if (mark != CHAIN_TREE || n == 1) { keep_alone(b, &node[0].call); return; }

    int wanted = 0;
    for (size_t i = 0; i < n && !wanted; i++) wanted = notable_wants(b->notable, &node[i].call, 0);
    if (!wanted) return;

    /* A big tree keeps its top call and the slowest of the others. `least` is
     * the total time a call needs to be among them; `at_least` is how many
     * calls with exactly that time still have a place. */
    uint64_t least = 0;
    size_t   at_least = n, cut = 0;
    if (n > NOTABLE_TREE_MAX) {
        uint64_t *total = malloc((n - 1) * sizeof(*total));
        if (total == NULL) { keep_alone(b, &node[0].call); return; }
        for (size_t i = 1; i < n; i++) total[i - 1] = node[i].call.t_end - node[i].call.t_send;
        qsort(total, n - 1, sizeof(*total), by_total_desc);
        least = total[NOTABLE_TREE_MAX - 2];
        at_least = 0;
        for (size_t i = 0; i < NOTABLE_TREE_MAX - 1; i++) if (total[i] == least) at_least++;
        free(total);
        cut = n - NOTABLE_TREE_MAX;
    }

    size_t lines = 0;
    buf_reset(&b->line);
    for (size_t i = 0; i < n; i++) {
        if (i > 0 && n > NOTABLE_TREE_MAX) {
            uint64_t t = node[i].call.t_end - node[i].call.t_send;
            if (t < least) continue;
            if (t == least) { if (at_least == 0) continue; at_least--; }
        }
        if (lines > 0) buf_puts(&b->line, "\n");
        call_json(&b->line, &node[i].call, b->nm, b->info, 1);
        lines++;
    }
    if (buf_ok(&b->line)) notable_keep_tree(b->notable, &node[0].call, b->line.p, b->line.len, lines, cut);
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

    b->nm = nm;
    b->info = info;
    if (b->tail) keep_alone(b, c);       /* a tail: every call, the moment it ends */
    else         chain_add(b->chain, c); /* otherwise it waits for its tree: on_tree() */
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

/* Which of the open calls are in a deadlock that has been reported? Sets
 * mark[i] to the deadlock's number, from 1, the oldest first, or to 0. A
 * knot the tracker sees is only a deadlock once it has lasted a second
 * (deadlock.h), so the batch says what the terminal says. */
static void mark_deadlocks(const struct deadlock *dl, const struct ms_open *open, size_t n, uint64_t now_ns, int *mark)
{
    for (size_t i = 0; i < n; i++) mark[i] = 0;
    if (dl == NULL) return;
    struct dl_event ev[DEADLOCK_MAX_KNOTS];
    size_t on = deadlock_current(dl, ev, DEADLOCK_MAX_KNOTS, now_ns);
    for (size_t e = 0; e < on && e < DEADLOCK_MAX_KNOTS; e++) {
        /* The knot's number as the tracker has it now: that of any of its calls that is still open. */
        int knot = 0;
        for (size_t c = 0; c < ev[e].n && knot == 0; c++)
            for (size_t i = 0; i < n && knot == 0; i++)
                if (open[i].id == ev[e].calls[c].id) knot = open[i].knot;
        if (knot == 0) continue;
        for (size_t i = 0; i < n; i++)
            if (open[i].knot == knot) mark[i] = (int)e + 1;
    }
}

static int open_row(struct batch *b, const struct ms_open *o, uint64_t age_ns, int deadlock, const struct batch_src *src)
{
    char client[40], server[40];
    fmt_name(client, sizeof(client), src->nm, o->cpid);
    fmt_name(server, sizeof(server), src->nm, o->spid);
    buf_reset(&b->line);
    buf_puts(&b->line, "{\"k\":\"open\",\"client\":");
    buf_json_string(&b->line, client);
    buf_printf(&b->line, ",\"ctid\":%d,\"server\":", o->ctid);
    buf_json_string(&b->line, server);
    buf_printf(&b->line, ",\"age_us\":%llu,\"received\":%s,\"id\":%llu,\"parent\":",
               (unsigned long long)(age_ns / 1000), o->received ? "true" : "false", (unsigned long long)o->id);
    if (o->parent_id != 0) buf_printf(&b->line, "%llu", (unsigned long long)o->parent_id);
    else                   buf_puts(&b->line, "null");
    buf_printf(&b->line, ",\"root\":%llu,\"stid\":", (unsigned long long)o->root_id);
    if (o->received && o->stid != 0) buf_printf(&b->line, "%d", o->stid);
    else                             buf_puts(&b->line, "null");
    buf_printf(&b->line, ",\"deadlock\":%d}", deadlock);
    return add_line(b);
}

/* The calls that are stuck right now: those in a deadlock first, whatever
 * their age, so that the limit never cuts one off; then those that have been
 * open for longer than the slow limit. */
static void open_rows(struct batch *b, uint64_t now_ns, const struct batch_src *src)
{
    if (src->tr == NULL) return;
    size_t n = tracker_open(src->tr, NULL, 0);
    if (n == 0) return;
    struct ms_open *open = malloc(n * sizeof(*open));
    int            *mark = malloc(n * sizeof(*mark));
    if (open == NULL || mark == NULL) { free(open); free(mark); return; }
    size_t got = tracker_open(src->tr, open, n);
    if (got < n) n = got;
    mark_deadlocks(src->dl, open, n, now_ns, mark);

    size_t listed = 0;
    for (int first = 1; first >= 0; first--) {
        for (size_t i = 0; i < n && listed < BATCH_MAX_OPEN; i++) {
            if ((mark[i] != 0) != first) continue;
            uint64_t age = now_ns > open[i].t_send ? now_ns - open[i].t_send : 0;
            if (!first && age < b->slow_ns) continue;
            if (!filter_pass_open(src->self, open[i].cpid, open[i].spid, src->nm)) continue;   /* not msgscope's own */
            if (open_row(b, &open[i], age, mark[i], src)) listed++;
        }
    }
    free(open);
    free(mark);
}

static uint64_t lines_in(const char *unit)
{
    uint64_t n = 1;
    for (const char *p = unit; (p = strchr(p, '\n')) != NULL; p++) n++;
    return n;
}

/* The calls sent in full. Returns how many were left out: beyond the limit of notable, or of the batch's size. */
static uint64_t call_lines(struct batch *b)
{
    const char *const *line = NULL;
    uint64_t left_out = 0;
    size_t n = notable_take(b->notable, &line, &left_out);
    for (size_t i = 0; i < n; i++) {                 /* a unit is one line, or the lines of a tree: it goes whole or not */
        size_t len = strlen(line[i]);
        if (b->body.len + len + 1 > BATCH_MAX_BYTES - HELLO_ROOM) {
            for (size_t j = i; j < n; j++) left_out += lines_in(line[j]);
            break;
        }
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

    /* Calls that waited five seconds for their top call, or whose top call is gone, are
     * judged now, each alone. */
    if (src->nm != NULL) b->nm = src->nm;
    if (src->info != NULL) b->info = src->info;
    chain_sweep(b->chain, src->tr, now_ns);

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
