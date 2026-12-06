/* agg: see agg.h. */
#include "agg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME_LEN 40
#define WORD_LEN 24
#define BUCKETS  2048                    /* a power of two, twice the row limit */

struct row {
    char     client[NAME_LEN], server[NAME_LEN], type[WORD_LEN], result[WORD_LEN];
    uint64_t n, total_ns, max_ns;
    int      next;                       /* the next row in the same bucket, as an index; -1 at the end */
};

struct agg {
    struct row     *row;                 /* in the order the rows first came up */
    size_t          n, cap;
    int             bucket[BUCKETS];     /* the first row of each bucket; -1 when empty */
    int             other;               /* the "(other)" row; -1 when there is none */
    uint64_t        in_other, taken_in_other;
    int             taken;               /* agg_take() handed this interval out: the next add starts a new one */
    struct agg_row *out;
    size_t          out_cap;
};

static void clear(struct agg *a)
{
    a->n = 0;
    a->other = -1;
    a->in_other = 0;
    a->taken = 0;
    for (int i = 0; i < BUCKETS; i++) a->bucket[i] = -1;
}

struct agg *agg_new(void)
{
    struct agg *a = calloc(1, sizeof(*a));
    if (a != NULL) clear(a);
    return a;
}

void agg_free(struct agg *a)
{
    if (a == NULL) return;
    free(a->row);
    free(a->out);
    free(a);
}

static unsigned hash(const struct row *k)
{
    unsigned h = 2166136261u;            /* FNV-1a over the four words, with a 0 between them */
    const char *part[4] = { k->client, k->server, k->type, k->result };
    for (int i = 0; i < 4; i++) {
        for (const char *p = part[i]; *p != '\0'; p++) h = (h ^ (unsigned char)*p) * 16777619u;
        h *= 16777619u;
    }
    return h & (BUCKETS - 1);
}

static int same(const struct row *a, const struct row *b)
{
    return strcmp(a->client, b->client) == 0 && strcmp(a->server, b->server) == 0 &&
           strcmp(a->type, b->type) == 0 && strcmp(a->result, b->result) == 0;
}

/* Appends a row with this key. NULL when memory ran out. */
static struct row *append(struct agg *a, const struct row *key)
{
    if (a->n == a->cap) {
        size_t      cap = a->cap != 0 ? a->cap * 2 : 64;
        struct row *r = realloc(a->row, cap * sizeof(*r));
        if (r == NULL) return NULL;
        a->row = r;
        a->cap = cap;
    }
    struct row *r = &a->row[a->n];
    *r = *key;
    r->n = r->total_ns = r->max_ns = 0;
    r->next = -1;
    a->n++;
    return r;
}

static void count(struct row *r, uint64_t total_ns)
{
    r->n++;
    r->total_ns += total_ns;
    if (total_ns > r->max_ns) r->max_ns = total_ns;
}

void agg_add(struct agg *a, const char *client, const char *server, const char *type, const char *result, uint64_t total_ns)
{
    if (a->taken) clear(a);

    struct row key;
    memset(&key, 0, sizeof(key));
    snprintf(key.client, sizeof(key.client), "%s", client);    /* a longer name is cut here */
    snprintf(key.server, sizeof(key.server), "%s", server);
    snprintf(key.type, sizeof(key.type), "%s", type);
    snprintf(key.result, sizeof(key.result), "%s", result);

    unsigned h = hash(&key);
    for (int i = a->bucket[h]; i != -1; i = a->row[i].next)
        if (same(&a->row[i], &key)) { count(&a->row[i], total_ns); return; }

    if (a->n < AGG_MAX_ROWS + (a->other != -1 ? 1u : 0u)) {    /* room for a row of its own */
        struct row *r = append(a, &key);
        if (r == NULL) return;
        r->next = a->bucket[h];
        a->bucket[h] = (int)(a->n - 1);
        count(r, total_ns);
        return;
    }

    /* The limit is reached: this call is counted in the one row for all the rest. */
    if (a->other == -1) {
        struct row o;
        memset(&o, 0, sizeof(o));
        snprintf(o.client, sizeof(o.client), "%s", AGG_OTHER);
        snprintf(o.server, sizeof(o.server), "%s", AGG_OTHER);
        snprintf(o.type, sizeof(o.type), "-");
        snprintf(o.result, sizeof(o.result), "-");
        if (append(a, &o) == NULL) return;                     /* not put into a bucket: it is found by a->other */
        a->other = (int)(a->n - 1);
    }
    count(&a->row[a->other], total_ns);
    a->in_other++;
}

size_t agg_take(struct agg *a, const struct agg_row **rows)
{
    *rows = NULL;
    if (a->taken) {                      /* nothing was added since the last take: an empty interval */
        clear(a);
        a->taken = 1;
        a->taken_in_other = 0;
        return 0;
    }
    if (a->n > a->out_cap) {
        struct agg_row *o = realloc(a->out, a->n * sizeof(*o));
        if (o == NULL) return 0;
        a->out = o;
        a->out_cap = a->n;
    }
    size_t n = 0;
    for (size_t i = 0; i < a->n; i++) {  /* "(other)" goes last */
        if ((int)i == a->other) continue;
        const struct row *r = &a->row[i];
        a->out[n++] = (struct agg_row){ r->client, r->server, r->type, r->result, r->n, r->total_ns, r->max_ns };
    }
    if (a->other != -1) {
        const struct row *r = &a->row[a->other];
        a->out[n++] = (struct agg_row){ r->client, r->server, r->type, r->result, r->n, r->total_ns, r->max_ns };
    }
    a->taken = 1;
    a->taken_in_other = a->in_other;
    *rows = n > 0 ? a->out : NULL;
    return n;
}

uint64_t agg_calls_in_other(const struct agg *a)
{
    return a->taken ? a->taken_in_other : a->in_other;
}
