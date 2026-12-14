/* chain: see chain.h. */
#include "chain.h"

#include <stdlib.h>
#include <string.h>

#define ROOT_SLOTS 1024     /* a power of two */
#define GONE_MAX   256

/* Time that went out before its place in a tree did: a call was handed out
 * alone while its top call was open. The call it was made inside still has
 * to count that time as spent inside it. */
struct gone { uint64_t parent_id, root_id, ns; };

struct chain {
    chain_cb           cb;
    void              *user;

    /* The kept calls, in the order they ended: kept[head .. head + n_kept - 1]. */
    struct ms_call    *kept;
    size_t             head, n_kept, cap_kept;
    unsigned short     per_root[ROOT_SLOTS];   /* how many kept calls have a top call whose id falls here */

    struct gone        gone[GONE_MAX];
    size_t             n_gone;

    /* Scratch for the tree that is handed out. */
    struct chain_node *sorted, *tree;
    int               *work;
    size_t             cap_tree;
};

struct chain *chain_new(chain_cb cb, void *user)
{
    struct chain *ch = calloc(1, sizeof(*ch));
    if (ch != NULL) { ch->cb = cb; ch->user = user; }
    return ch;
}

void chain_free(struct chain *ch)
{
    if (ch == NULL) return;
    free(ch->kept);
    free(ch->sorted);
    free(ch->tree);
    free(ch->work);
    free(ch);
}

size_t chain_kept(const struct chain *ch)
{
    return ch->n_kept;
}

static uint64_t total_ns(const struct ms_call *c)
{
    return c->t_end > c->t_send ? c->t_end - c->t_send : 0;
}

static unsigned short *root_slot(struct chain *ch, uint64_t root_id)
{
    return &ch->per_root[root_id & (ROOT_SLOTS - 1)];
}

/* ---------------------------------------------------------------- time that went out early */

static void gone_add(struct chain *ch, const struct ms_call *c)
{
    for (size_t i = 0; i < ch->n_gone; i++)
        if (ch->gone[i].parent_id == c->parent_id) { ch->gone[i].ns += total_ns(c); return; }
    if (ch->n_gone == GONE_MAX) return;          /* full: that parent's OWN will show too much. Rare, and not worth more. */
    struct gone *g = &ch->gone[ch->n_gone++];
    g->parent_id = c->parent_id;
    g->root_id = c->root_id;
    g->ns = total_ns(c);
}

/* The time noted for the calls made inside this one. The note is used up. */
static uint64_t gone_take(struct chain *ch, uint64_t id)
{
    for (size_t i = 0; i < ch->n_gone; i++) {
        if (ch->gone[i].parent_id != id) continue;
        uint64_t ns = ch->gone[i].ns;
        ch->gone[i] = ch->gone[--ch->n_gone];
        return ns;
    }
    return 0;
}

/* ---------------------------------------------------------------- one call alone */

static void hand_out_alone(struct chain *ch, const struct ms_call *c, enum chain_mark mark)
{
    struct chain_node nd;
    nd.call = *c;
    nd.inner_ns = gone_take(ch, c->id);
    /* Its top call may still end, and so may the call it was made inside. */
    if (mark != CHAIN_LATE && c->parent_id != 0) gone_add(ch, c);
    if (ch->cb != NULL) ch->cb(&nd, 1, mark, ch->user);
}

/* ---------------------------------------------------------------- keeping */

static void drop_oldest(struct chain *ch, enum chain_mark mark)
{
    struct ms_call c = ch->kept[ch->head];
    ch->head++;
    ch->n_kept--;
    if (ch->n_kept == 0) ch->head = 0;
    (*root_slot(ch, c.root_id))--;
    hand_out_alone(ch, &c, mark);
}

static void keep(struct chain *ch, const struct ms_call *c)
{
    if (ch->n_kept == CHAIN_MAX) drop_oldest(ch, CHAIN_EARLY);

    if (ch->head + ch->n_kept == ch->cap_kept) {
        /* Half the room is free at the front: move down. Less than half: grow
         * instead, so that a full list is not moved for every call that
         * comes. It never grows past twice CHAIN_MAX. */
        if (ch->head > 0 && ch->head * 2 >= ch->cap_kept) {
            memmove(ch->kept, ch->kept + ch->head, ch->n_kept * sizeof(*ch->kept));
            ch->head = 0;
        } else {
            size_t cap = ch->cap_kept ? ch->cap_kept * 2 : 16;
            struct ms_call *k = realloc(ch->kept, cap * sizeof(*k));
            if (k == NULL) { hand_out_alone(ch, c, CHAIN_EARLY); return; }   /* out of memory: it goes out now */
            ch->kept = k;
            ch->cap_kept = cap;
        }
    }
    ch->kept[ch->head + ch->n_kept++] = *c;
    (*root_slot(ch, c->root_id))++;
}

/* ---------------------------------------------------------------- a whole tree */

static int by_id(const void *a, const void *b)
{
    const struct chain_node *x = a, *y = b;
    return x->call.id < y->call.id ? -1 : x->call.id > y->call.id;
}

static int room_for_tree(struct chain *ch, size_t n)
{
    if (n <= ch->cap_tree) return 1;
    size_t cap = ch->cap_tree ? ch->cap_tree : 16;
    while (cap < n) cap *= 2;
    struct chain_node *s = realloc(ch->sorted, cap * sizeof(*s));
    if (s != NULL) ch->sorted = s;
    struct chain_node *t = realloc(ch->tree, cap * sizeof(*t));
    if (t != NULL) ch->tree = t;
    int *w = realloc(ch->work, cap * 4 * sizeof(*w));
    if (w != NULL) ch->work = w;
    if (s == NULL || t == NULL || w == NULL) return 0;
    ch->cap_tree = cap;
    return 1;
}

/* Where in sorted[0..n-1] the call with this id is, or -1. sorted[0] is the
 * top call; the others are in the order of their ids. */
static int find_node(const struct chain_node *sorted, size_t n, uint64_t id)
{
    if (sorted[0].call.id == id) return 0;
    size_t lo = 1, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sorted[mid].call.id < id) lo = mid + 1; else hi = mid;
    }
    return lo < n && sorted[lo].call.id == id ? (int)lo : -1;
}

/* A top call ended: it goes out with everything that was kept for it. */
static void hand_out_tree(struct chain *ch, const struct ms_call *top)
{
    /* How many are kept for it? Mostly none: then there is nothing to look through. */
    size_t m = 0;
    if (*root_slot(ch, top->id) > 0)
        for (size_t i = 0; i < ch->n_kept; i++)
            if (ch->kept[ch->head + i].root_id == top->id) m++;

    if (m == 0 || !room_for_tree(ch, m + 1)) {
        /* Alone. With no memory for a tree, what was kept for it goes out at the next sweep. */
        struct chain_node nd;
        nd.call = *top;
        nd.inner_ns = gone_take(ch, top->id);
        if (ch->cb != NULL) ch->cb(&nd, 1, CHAIN_TREE, ch->user);
        return;
    }

    /* Take them out of the kept list. */
    struct chain_node *s = ch->sorted;
    size_t n = 1, w = ch->head;
    s[0].call = *top;
    s[0].inner_ns = 0;
    for (size_t i = ch->head; i < ch->head + ch->n_kept; i++) {
        if (ch->kept[i].root_id == top->id) { s[n].call = ch->kept[i]; s[n].inner_ns = 0; n++; }
        else ch->kept[w++] = ch->kept[i];
    }
    ch->n_kept = w - ch->head;
    if (ch->n_kept == 0) ch->head = 0;
    *root_slot(ch, top->id) -= (unsigned short)m;
    qsort(s + 1, n - 1, sizeof(*s), by_id);          /* ids count up in the order calls began */

    /* Who is inside whom. A call begins after the call it was made inside,
     * so a parent always stands before its child here. first[] and next[]
     * list each call's children with the highest id first. */
    int *parent = ch->work, *first = parent + n, *next = first + n, *stack = next + n;
    int  loose = -1;                                 /* calls whose parent is not in the tree */
    for (size_t i = 0; i < n; i++) first[i] = -1;
    parent[0] = -1; next[0] = -1;
    for (size_t i = 1; i < n; i++) {
        int p = find_node(s, n, s[i].call.parent_id);
        if (p >= (int)i) p = -1;
        parent[i] = p;
        if (p >= 0) { next[i] = first[p]; first[p] = (int)i; s[p].inner_ns += total_ns(&s[i].call); }
        else        { next[i] = loose; loose = (int)i; }
    }

    /* The time of calls that went out early counts where they were made. */
    for (size_t i = 0; i < ch->n_gone; ) {
        if (ch->gone[i].root_id != top->id) { i++; continue; }
        int p = find_node(s, n, ch->gone[i].parent_id);
        if (p >= 0) s[p].inner_ns += ch->gone[i].ns;
        ch->gone[i] = ch->gone[--ch->n_gone];
    }

    /* Top first, then each call followed by the calls inside it. The loose
     * ones come last, each with what is inside it. */
    struct chain_node *t = ch->tree;
    size_t out = 0;
    int    sp = 0;
    for (int l = loose; l >= 0; l = next[l]) stack[sp++] = l;   /* highest id first, so the lowest is popped first */
    stack[sp++] = 0;
    while (sp > 0) {
        int i = stack[--sp];
        t[out++] = s[i];
        for (int c = first[i]; c >= 0; c = next[c]) stack[sp++] = c;
    }
    if (ch->cb != NULL) ch->cb(t, out, CHAIN_TREE, ch->user);
}

/* ---------------------------------------------------------------- in and out */

void chain_add(struct chain *ch, const struct ms_call *c)
{
    if (c->parent_id == 0)      hand_out_tree(ch, c);
    else if (c->root_open)      keep(ch, c);
    else                        hand_out_alone(ch, c, CHAIN_LATE);
}

void chain_sweep(struct chain *ch, const struct tracker *tr, uint64_t now_ns)
{
    if (ch->n_kept > 0) {
        /* Calls of one tree mostly stand together: the last answer is remembered. */
        uint64_t asked = 0;
        int      open = 1;
        size_t   end = ch->head + ch->n_kept, w = ch->head;
        for (size_t i = ch->head; i < end; i++) {
            struct ms_call c = ch->kept[i];
            enum chain_mark mark = CHAIN_TREE;       /* stays */
            if (tr != NULL) {
                if (c.root_id != asked) { asked = c.root_id; open = tracker_has(tr, asked); }
                if (!open) mark = CHAIN_ORPHAN;
            }
            if (mark == CHAIN_TREE && now_ns >= c.t_end && now_ns - c.t_end >= CHAIN_KEEP_NS) mark = CHAIN_EARLY;
            if (mark == CHAIN_TREE) { ch->kept[w++] = c; continue; }
            (*root_slot(ch, c.root_id))--;
            hand_out_alone(ch, &c, mark);
        }
        ch->n_kept = w - ch->head;
        if (ch->n_kept == 0) ch->head = 0;
    }

    /* Notes for a top call that is gone are of no use any more. */
    if (tr != NULL) {
        for (size_t i = 0; i < ch->n_gone; ) {
            if (tracker_has(tr, ch->gone[i].root_id)) i++;
            else ch->gone[i] = ch->gone[--ch->n_gone];
        }
    }
}

void chain_flush(struct chain *ch)
{
    while (ch->n_kept > 0) drop_oldest(ch, CHAIN_EARLY);
    ch->n_gone = 0;
}
