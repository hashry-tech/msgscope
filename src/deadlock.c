/* deadlock: see deadlock.h. */
#include "deadlock.h"

#include <stdlib.h>
#include <string.h>

/* One knot, as one look saw it. */
struct knot {
    int            used;
    int            alarmed;            /* the alarm for it was handed out */
    int            seen;               /* it is in the look that runs */
    uint64_t       key;                /* made from its client threads, in any order */
    size_t         n_all;              /* how many calls it has */
    uint64_t       first_seen_ns;      /* the first look that saw this very set of threads */
    uint64_t       formed_ns;          /* when the last of its calls was sent; older when it grew out of another knot */
    struct ms_open call[DEADLOCK_MAX_CALLS];   /* its calls, the oldest first */
    size_t         n;
};

struct deadlock {
    dl_cb              cb;
    void              *user;
    struct knot        knot[DEADLOCK_MAX_KNOTS];
    struct knot        fresh[DEADLOCK_MAX_KNOTS];   /* scratch of one look: the knots it sees for the first time */
    unsigned long long alarms;
};

struct deadlock *deadlock_new(dl_cb cb, void *user)
{
    struct deadlock *d = calloc(1, sizeof(*d));
    if (d != NULL) { d->cb = cb; d->user = user; }
    return d;
}

void deadlock_free(struct deadlock *d)
{
    free(d);
}

unsigned long long deadlock_alarms(const struct deadlock *d)
{
    return d->alarms;
}

size_t deadlock_active(const struct deadlock *d)
{
    size_t n = 0;
    for (int i = 0; i < DEADLOCK_MAX_KNOTS; i++)
        if (d->knot[i].used && d->knot[i].alarmed) n++;
    return n;
}

size_t deadlock_current(const struct deadlock *d, struct dl_event *out, size_t max, uint64_t now_ns)
{
    size_t n = 0;
    for (int i = 0; i < DEADLOCK_MAX_KNOTS; i++) {
        const struct knot *k = &d->knot[i];
        if (!k->used || !k->alarmed) continue;
        if (n < max) {
            /* The oldest first: each new one moves in before those that formed later. */
            size_t at = n;
            while (at > 0 && out[at - 1].formed_ns > k->formed_ns) { out[at] = out[at - 1]; at--; }
            memset(&out[at], 0, sizeof(out[at]));
            out[at].kind = DL_ALARM;
            out[at].calls = k->call;
            out[at].n = k->n;
            out[at].n_all = k->n_all;
            out[at].formed_ns = k->formed_ns;
            out[at].now_ns = now_ns;
            out[at].lasted_ns = now_ns > k->formed_ns ? now_ns - k->formed_ns : 0;
        }
        n++;
    }
    return n;
}

/* By knot number, and inside a knot the oldest call first. */
static int by_knot_then_age(const void *a, const void *b)
{
    const struct ms_open *x = a, *y = b;
    if (x->knot != y->knot)     return x->knot < y->knot ? -1 : 1;
    if (x->t_send != y->t_send) return x->t_send < y->t_send ? -1 : 1;
    if (x->cpid != y->cpid)     return x->cpid < y->cpid ? -1 : 1;
    if (x->ctid != y->ctid)     return x->ctid < y->ctid ? -1 : 1;
    return 0;
}

/* A number for one thread, well mixed, so that the sum over a knot's threads
 * tells one set of threads from another whatever order they come in. */
static uint64_t thread_hash(int pid, int tid)
{
    uint64_t x = ((uint64_t)(uint32_t)pid << 32) | (uint32_t)tid;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static int share_a_thread(const struct knot *a, const struct knot *b)
{
    for (size_t i = 0; i < a->n; i++)
        for (size_t j = 0; j < b->n; j++)
            if (a->call[i].cpid == b->call[j].cpid && a->call[i].ctid == b->call[j].ctid) return 1;
    return 0;
}

static void tell(struct deadlock *d, enum dl_kind kind, const struct knot *k, uint64_t now_ns)
{
    if (d->cb == NULL) return;
    struct dl_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.calls = k->call;
    ev.n = k->n;
    ev.n_all = k->n_all;
    ev.formed_ns = k->formed_ns;
    ev.now_ns = now_ns;
    ev.lasted_ns = now_ns > k->formed_ns ? now_ns - k->formed_ns : 0;
    d->cb(&ev, d->user);
}

void deadlock_check(struct deadlock *d, const struct ms_open *open, size_t n, uint64_t now_ns)
{
    /* The calls that are in a knot, sorted so that each knot is one run. */
    struct ms_open *in = NULL;
    size_t          n_in = 0;
    for (size_t i = 0; i < n; i++)
        if (open[i].knot > 0) n_in++;
    if (n_in > 0) in = malloc(n_in * sizeof(*in));
    if (in == NULL) n_in = 0;                    /* out of memory: this look sees no knot. The next one may. */
    for (size_t i = 0, k = 0; i < n && k < n_in; i++)
        if (open[i].knot > 0) in[k++] = open[i];
    if (n_in > 1) qsort(in, n_in, sizeof(*in), by_knot_then_age);

    for (int i = 0; i < DEADLOCK_MAX_KNOTS; i++) d->knot[i].seen = 0;

    /* Each knot of this look: one that is remembered, or a new one. */
    struct knot *fresh = d->fresh;
    size_t       n_fresh = 0;
    for (size_t at = 0; at < n_in; ) {
        size_t end = at;
        while (end < n_in && in[end].knot == in[at].knot) end++;

        struct knot now;
        memset(&now, 0, sizeof(now));
        now.used = 1;
        now.n_all = end - at;
        now.first_seen_ns = now_ns;
        for (size_t i = at; i < end; i++) {
            now.key += thread_hash(in[i].cpid, in[i].ctid);
            if (in[i].t_send > now.formed_ns) now.formed_ns = in[i].t_send;
            if (now.n < DEADLOCK_MAX_CALLS) now.call[now.n++] = in[i];
        }
        at = end;

        struct knot *old = NULL;
        for (int i = 0; i < DEADLOCK_MAX_KNOTS && old == NULL; i++)
            if (d->knot[i].used && !d->knot[i].seen && d->knot[i].key == now.key && d->knot[i].n_all == now.n_all)
                old = &d->knot[i];
        if (old != NULL) {
            /* The same threads as before. It keeps when it was first seen, and when it formed. */
            old->seen = 1;
            memcpy(old->call, now.call, sizeof(now.call));
            old->n = now.n;
            if (!old->alarmed && now_ns >= old->first_seen_ns && now_ns - old->first_seen_ns >= DEADLOCK_WAIT_NS) {
                old->alarmed = 1;
                d->alarms++;
                tell(d, DL_ALARM, old, now_ns);
            }
        } else if (n_fresh < DEADLOCK_MAX_KNOTS) {
            fresh[n_fresh++] = now;
        }
    }

    /* The remembered knots this look did not see. One whose threads are in a
     * new knot has grown or shrunk into it: the deadlock is not over, so
     * nothing is said, and the new knot is as old as this one was. One whose
     * threads are all free again is over. */
    for (int i = 0; i < DEADLOCK_MAX_KNOTS; i++) {
        struct knot *k = &d->knot[i];
        if (!k->used || k->seen) continue;
        int lives_on = 0;
        for (size_t j = 0; j < n_fresh; j++) {
            if (!share_a_thread(k, &fresh[j])) continue;
            lives_on = 1;
            if (k->formed_ns < fresh[j].formed_ns) fresh[j].formed_ns = k->formed_ns;
        }
        if (!lives_on && k->alarmed) tell(d, DL_OVER, k, now_ns);
        k->used = 0;
    }

    /* The new knots are remembered. Their second starts now. */
    for (size_t j = 0; j < n_fresh; j++)
        for (int i = 0; i < DEADLOCK_MAX_KNOTS; i++)
            if (!d->knot[i].used) { d->knot[i] = fresh[j]; break; }

    free(in);
}
