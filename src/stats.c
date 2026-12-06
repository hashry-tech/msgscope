/* stats: see stats.h. */
#include "stats.h"
#include "fmt.h"

#include <stdlib.h>
#include <string.h>

#define NAME_MAX_LEN 40

struct pair {
    char     client[NAME_MAX_LEN], server[NAME_MAX_LEN];
    uint64_t calls, unblocked, total_ns, max_ns;
    unsigned blocked;
    uint64_t oldest_ns;
};

struct stats {
    struct pair *pair;
    size_t       n, cap;
    uint64_t     calls;
    size_t      *order;          /* scratch for stats_rows */
    size_t       order_cap;
};

struct stats *stats_new(void)
{
    return calloc(1, sizeof(struct stats));
}

void stats_free(struct stats *st)
{
    if (st == NULL) return;
    free(st->pair);
    free(st->order);
    free(st);
}

static struct pair *find_or_add(struct stats *st, const char *client, const char *server)
{
    for (size_t i = 0; i < st->n; i++)
        if (strncmp(st->pair[i].client, client, NAME_MAX_LEN - 1) == 0 &&
            strncmp(st->pair[i].server, server, NAME_MAX_LEN - 1) == 0)
            return &st->pair[i];
    if (st->n == st->cap) {
        size_t       cap = st->cap ? st->cap * 2 : 32;
        struct pair *p = realloc(st->pair, cap * sizeof(*p));
        if (p == NULL) return NULL;
        st->pair = p;
        st->cap = cap;
    }
    struct pair *p = &st->pair[st->n++];
    memset(p, 0, sizeof(*p));
    strncpy(p->client, client, NAME_MAX_LEN - 1);
    strncpy(p->server, server, NAME_MAX_LEN - 1);
    return p;
}

void stats_add(struct stats *st, const char *client, const char *server, const struct ms_call *c)
{
    struct pair *p = find_or_add(st, client, server);
    if (p == NULL) return;
    uint64_t total = c->t_end - c->t_send;
    p->calls++;
    p->total_ns += total;
    if (total > p->max_ns) p->max_ns = total;
    if (c->result == MS_UNBLOCKED) p->unblocked++;
    st->calls++;
}

uint64_t stats_calls(const struct stats *st)
{
    return st->calls;
}

/* What a row is ranked by: its worst finished call, or the age of a call still open if that is longer. */
static uint64_t weight(const struct pair *p)
{
    return p->oldest_ns > p->max_ns ? p->oldest_ns : p->max_ns;
}

static const struct stats *sort_st;
static int by_weight(const void *a, const void *b)
{
    const struct pair *x = &sort_st->pair[*(const size_t *)a], *y = &sort_st->pair[*(const size_t *)b];
    uint64_t wx = weight(x), wy = weight(y);
    if (wx != wy) return wx > wy ? -1 : 1;
    if (x->calls != y->calls) return x->calls > y->calls ? -1 : 1;
    int c = strcmp(x->client, y->client);
    return c != 0 ? c : strcmp(x->server, y->server);
}

size_t stats_rows(struct stats *st, const struct tracker *tr, const struct names *nm,
                  const struct filter *f, struct stats_row *out, size_t max)
{
    /* the calls open right now, per pair */
    for (size_t i = 0; i < st->n; i++) { st->pair[i].blocked = 0; st->pair[i].oldest_ns = 0; }
    size_t nopen = tr != NULL ? tracker_open(tr, NULL, 0) : 0;
    if (nopen > 0) {
        struct ms_open *open = malloc(nopen * sizeof(*open));
        if (open != NULL) {
            uint64_t now = tracker_now(tr);
            nopen = tracker_open(tr, open, nopen);
            for (size_t i = 0; i < nopen; i++) {
                if (!filter_pass_open(f, open[i].cpid, open[i].spid, nm)) continue;
                char cn[NAME_MAX_LEN], sn[NAME_MAX_LEN];
                fmt_name(cn, sizeof(cn), nm, open[i].cpid);
                fmt_name(sn, sizeof(sn), nm, open[i].spid);
                struct pair *p = find_or_add(st, cn, sn);
                if (p == NULL) continue;
                uint64_t age = now > open[i].t_send ? now - open[i].t_send : 0;
                p->blocked++;
                if (age > p->oldest_ns) p->oldest_ns = age;
            }
            free(open);
        }
    }

    /* the rows worth showing, the worst first */
    if (st->n > st->order_cap) {
        size_t *o = realloc(st->order, st->n * sizeof(*o));
        if (o == NULL) return 0;
        st->order = o;
        st->order_cap = st->n;
    }
    size_t rows = 0;
    for (size_t i = 0; i < st->n; i++)
        if (st->pair[i].calls > 0 || st->pair[i].blocked > 0)
            st->order[rows++] = i;
    if (rows > 1) {
        sort_st = st;
        qsort(st->order, rows, sizeof(*st->order), by_weight);
    }

    for (size_t i = 0; i < rows && i < max && out != NULL; i++) {
        const struct pair *p = &st->pair[st->order[i]];
        out[i].client = p->client; out[i].server = p->server;
        out[i].calls = p->calls; out[i].unblocked = p->unblocked;
        out[i].total_ns = p->total_ns; out[i].max_ns = p->max_ns;
        out[i].blocked = p->blocked; out[i].oldest_ns = p->oldest_ns;
    }
    return rows;
}
