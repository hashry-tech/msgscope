/* notable: see notable.h. */
#include "notable.h"

#include <stdlib.h>
#include <string.h>

/* One unit: a line, or the lines of a tree. */
struct kept {
    char    *line;
    uint64_t total_ns, t_end, no;        /* of the call, or of a tree's top call. no: the order they were kept in, to break a tie */
    size_t   lines;                      /* how many lines the unit has */
};

struct notable {
    uint64_t      slow_ns;
    struct kept  *k;
    size_t        n, cap;
    size_t        n_lines;               /* lines in all the kept units */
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
    n->n_lines = 0;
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

/* Appends a unit. Returns 0 when memory ran out. */
static int append(struct notable *n, const struct ms_call *top, const char *text, size_t len, size_t lines)
{
    if (n->n == n->cap) {
        size_t       cap = n->cap != 0 ? n->cap * 2 : 32;
        struct kept *k = realloc(n->k, cap * sizeof(*k));
        if (k == NULL) return 0;
        n->k = k;
        n->cap = cap;
    }
    char *p = copy(text, len);
    if (p == NULL) return 0;
    n->k[n->n++] = (struct kept){ p, top->t_end - top->t_send, top->t_end, n->next_no++, lines };
    n->n_lines += lines;
    return 1;
}

static void remove_unit(struct notable *n, size_t i)
{
    free(n->k[i].line);
    n->n_lines -= n->k[i].lines;
    n->k[i] = n->k[--n->n];              /* the order does not matter here: notable_take() sorts */
}

/* The unit whose (top) call was the fastest, among those faster than total_ns. n->n when there is none. */
static size_t fastest_below(const struct notable *n, uint64_t total_ns)
{
    size_t best = n->n;
    for (size_t i = 0; i < n->n; i++)
        if (n->k[i].total_ns < total_ns && (best == n->n || n->k[i].total_ns < n->k[best].total_ns)) best = i;
    return best;
}

static void keep_unit(struct notable *n, const struct ms_call *top, const char *text, size_t len, size_t lines, int tail)
{
    if (n->taken) clear(n);
    if (lines == 0) return;

    uint64_t total = top->t_end - top->t_send;
    size_t   limit = tail ? NOTABLE_TAIL_MAX : NOTABLE_MAX;

    if (n->n_lines + lines > limit) {
        /* A tail keeps the first ones: nothing says one call is worth more.
         * Otherwise the slowest are kept: this unit may push faster ones out.
         * It goes in only if they free enough room; else it is left out whole. */
        size_t freed = 0;
        if (!tail && lines <= limit)
            for (size_t i = 0; i < n->n; i++)
                if (n->k[i].total_ns < total) freed += n->k[i].lines;
        if (n->n_lines - freed + lines > limit) { n->left_out += lines; return; }
        while (n->n_lines + lines > limit) {
            size_t i = fastest_below(n, total);
            if (i == n->n) break;        /* cannot be: `freed` said there is enough */
            n->left_out += n->k[i].lines;
            remove_unit(n, i);
        }
    }
    if (!append(n, top, text, len, lines)) n->left_out += lines;
}

void notable_keep(struct notable *n, const struct ms_call *c, const char *line, size_t len, int tail)
{
    keep_unit(n, c, line, len, 1, tail);
}

void notable_keep_tree(struct notable *n, const struct ms_call *top, const char *text, size_t len, size_t lines, uint64_t cut)
{
    keep_unit(n, top, text, len, lines, 0);
    n->left_out += cut;                  /* after keep_unit: it starts a new interval when the last one was taken */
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
