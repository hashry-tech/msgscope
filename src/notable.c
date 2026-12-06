/* notable: see notable.h. */
#include "notable.h"

#include <stdlib.h>
#include <string.h>

struct kept {
    char    *line;
    uint64_t total_ns, t_end, no;        /* no: the order they were kept in, to break a tie */
};

struct notable {
    uint64_t      slow_ns;
    struct kept  *k;
    size_t        n, cap;
    uint64_t      left_out, next_no;
    int           taken;                 /* notable_take() handed this interval out: the next keep starts a new one */
    const char  **lines;
    size_t        lines_cap;
};

struct notable *notable_new(uint64_t slow_ns)
{
    struct notable *n = calloc(1, sizeof(*n));
    if (n != NULL) n->slow_ns = slow_ns;
    return n;
}

static void clear(struct notable *n)
{
    for (size_t i = 0; i < n->n; i++) free(n->k[i].line);
    n->n = 0;
    n->left_out = 0;
    n->next_no = 0;
    n->taken = 0;
}

void notable_free(struct notable *n)
{
    if (n == NULL) return;
    clear(n);
    free(n->k);
    free(n->lines);
    free(n);
}

int notable_wants(const struct notable *n, const struct ms_call *c, int tail)
{
    if (tail) return 1;
    if (c->result == MS_UNBLOCKED) return 1;                   /* no reply: a timeout, or the server died */
    return c->t_end - c->t_send >= n->slow_ns;
}

static char *copy(const char *line, size_t len)
{
    char *p = malloc(len + 1);
    if (p == NULL) return NULL;
    memcpy(p, line, len);
    p[len] = '\0';
    return p;
}

void notable_keep(struct notable *n, const struct ms_call *c, const char *line, size_t len, int tail)
{
    if (n->taken) clear(n);

    uint64_t total = c->t_end - c->t_send;
    size_t   limit = tail ? NOTABLE_TAIL_MAX : NOTABLE_MAX;

    if (n->n >= limit) {
        n->left_out++;
        if (tail) return;                /* a tail keeps the first ones: nothing says one call is worth more */
        size_t fastest = 0;              /* otherwise the slowest are kept: this one may push the fastest out */
        for (size_t i = 1; i < n->n; i++)
            if (n->k[i].total_ns < n->k[fastest].total_ns) fastest = i;
        if (total <= n->k[fastest].total_ns) return;
        char *p = copy(line, len);
        if (p == NULL) return;
        free(n->k[fastest].line);
        n->k[fastest] = (struct kept){ p, total, c->t_end, n->next_no++ };
        return;
    }

    if (n->n == n->cap) {
        size_t       cap = n->cap != 0 ? n->cap * 2 : 32;
        struct kept *k = realloc(n->k, cap * sizeof(*k));
        if (k == NULL) { n->left_out++; return; }
        n->k = k;
        n->cap = cap;
    }
    char *p = copy(line, len);
    if (p == NULL) { n->left_out++; return; }
    n->k[n->n++] = (struct kept){ p, total, c->t_end, n->next_no++ };
}

static int by_end(const void *a, const void *b)
{
    const struct kept *x = a, *y = b;
    if (x->t_end != y->t_end) return x->t_end < y->t_end ? -1 : 1;
    if (x->no != y->no) return x->no < y->no ? -1 : 1;
    return 0;
}

size_t notable_take(struct notable *n, const char *const **lines, uint64_t *left_out)
{
    *lines = NULL;
    if (n->taken) clear(n);              /* nothing was kept since the last take: an empty interval */
    if (left_out != NULL) *left_out = n->left_out;
    n->taken = 1;
    if (n->n == 0) return 0;

    if (n->n > n->lines_cap) {
        const char **l = realloc(n->lines, n->n * sizeof(*l));
        if (l == NULL) return 0;
        n->lines = l;
        n->lines_cap = n->n;
    }
    if (n->n > 1) qsort(n->k, n->n, sizeof(*n->k), by_end);
    for (size_t i = 0; i < n->n; i++) n->lines[i] = n->k[i].line;
    *lines = n->lines;
    return n->n;
}
