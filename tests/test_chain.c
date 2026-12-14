/*
 * Tests for the trees of calls (src/chain.c).
 *
 * Runs on any machine, from the top of the repo: make host-test
 *
 * The tracker hands out each call alone, with the id of the call it was made
 * inside (tests/test_tracker.c). These tests hand such calls to chain_add()
 * and look at what comes back, and when. A kept call is in one of five
 * states: kept, in its tree, late, orphan, early.
 */
#include "t.h"
#include "../src/chain.h"
#include "../src/decoder.h"

#include <stdlib.h>

#define MS(x) ((uint64_t)((x) * 1000000.0))

enum { C = 2502680, R = 2600001, S = 2441238, S2 = 143370 };

/* What the chain handed out, in order. */
#define MAX_OUT  64
#define MAX_NODE 8
struct out {
    int             n;                        /* times the callback ran */
    enum chain_mark mark[MAX_OUT];
    size_t          size[MAX_OUT];            /* calls in each */
    uint64_t        id[MAX_OUT][MAX_NODE];
    uint64_t        inner[MAX_OUT][MAX_NODE];
    unsigned long long calls;                 /* calls handed out in all */
};

static void on_tree(const struct chain_node *node, size_t n, enum chain_mark mark, void *user)
{
    struct out *o = user;
    o->calls += n;
    if (o->n < MAX_OUT) {
        o->mark[o->n] = mark;
        o->size[o->n] = n;
        for (size_t i = 0; i < n && i < MAX_NODE; i++) {
            o->id[o->n][i] = node[i].call.id;
            o->inner[o->n][i] = node[i].inner_ns;
        }
    }
    o->n++;
}

/* A finished call as the tracker hands it out. It began at start_ms and took total_ms. */
static struct ms_call a_call(uint64_t id, uint64_t parent, uint64_t root, int depth, int root_open,
                             double start_ms, double total_ms)
{
    struct ms_call c;
    memset(&c, 0, sizeof(c));
    c.cpid = C; c.ctid = 1; c.spid = S; c.stid = 1;
    c.id = id; c.parent_id = parent; c.root_id = root; c.depth = depth; c.root_open = root_open;
    c.t_send = MS(start_ms); c.t_recv = c.t_send + 1000; c.t_end = c.t_send + MS(total_ms);
    return c;
}
#define TOP(id, start, total)                 a_call(id, 0, id, 0, 0, start, total)
#define INNER(id, parent, root, depth, start, total)  a_call(id, parent, root, depth, 1, start, total)

static void add(struct chain *ch, struct ms_call c) { chain_add(ch, &c); }

/* ---------------------------------------------------------------- trees */

static void test_single_call_is_its_own_tree(void)     /* the chains view: finished > in its tree */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);
    add(ch, TOP(1, 100, 50));
    CHECK_EQ(o.n, 1);                             /* at once: nothing to wait for */
    CHECK_EQ(o.mark[0], CHAIN_TREE);
    CHECK_EQ(o.size[0], 1);
    CHECK_EQ(o.id[0][0], 1);
    CHECK_EQ(o.inner[0][0], 0);
    CHECK_EQ(chain_kept(ch), 0);
    chain_free(ch);
}

static void test_tree_of_three(void)              /* edge case: a chain three programs deep; claim NeverTreeOfThree */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);

    add(ch, INNER(3, 2, 1, 2, 120, 6));           /* the innermost call ends first */
    CHECK_EQ(o.n, 0);                             /* kept: its top call is open */
    CHECK_EQ(chain_kept(ch), 1);
    add(ch, INNER(2, 1, 1, 1, 110, 50));
    CHECK_EQ(o.n, 0);
    CHECK_EQ(chain_kept(ch), 2);
    add(ch, TOP(1, 100, 61));                     /* the top call ends: the whole tree, top first */
    CHECK_EQ(o.n, 1);
    CHECK_EQ(o.mark[0], CHAIN_TREE);
    CHECK_EQ(o.size[0], 3);
    CHECK_EQ(o.id[0][0], 1);
    CHECK_EQ(o.id[0][1], 2);
    CHECK_EQ(o.id[0][2], 3);
    CHECK_EQ(o.inner[0][0], MS(50));              /* the time of the calls made directly inside each */
    CHECK_EQ(o.inner[0][1], MS(6));
    CHECK_EQ(o.inner[0][2], 0);
    CHECK_EQ(chain_kept(ch), 0);
    CHECK_EQ(o.calls, 3);
    chain_free(ch);
}

static void test_tree_is_in_start_order(void)     /* a call follows the call it was made inside; sisters by their start */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);

    /* 1 > 2 > 3, then 1 > 4 > 5, and 1 > 6. They end in another order. */
    add(ch, INNER(3, 2, 1, 2, 12, 1));
    add(ch, INNER(5, 4, 1, 2, 32, 2));
    add(ch, INNER(6, 1, 1, 1, 40, 3));
    add(ch, INNER(4, 1, 1, 1, 30, 5));
    add(ch, INNER(2, 1, 1, 1, 10, 4));
    add(ch, INNER(9, 8, 8, 1, 50, 1));            /* a call of another tree: it stays */
    add(ch, TOP(1, 5, 60));
    CHECK_EQ(o.n, 1);
    CHECK_EQ(o.size[0], 6);
    static const uint64_t want[6] = { 1, 2, 3, 4, 5, 6 };
    for (int i = 0; i < 6; i++) CHECK_EQ(o.id[0][i], want[i]);
    CHECK_EQ(o.inner[0][0], MS(4 + 5 + 3));       /* 2, 4 and 6 were made directly inside 1 */
    CHECK_EQ(o.inner[0][3], MS(2));               /* 5 inside 4 */
    CHECK_EQ(chain_kept(ch), 1);                  /* call 9 still waits for call 8 */
    add(ch, TOP(8, 45, 10));
    CHECK_EQ(o.n, 2);
    CHECK_EQ(o.size[1], 2);
    CHECK_EQ(o.id[1][1], 9);
    CHECK_EQ(chain_kept(ch), 0);
    chain_free(ch);
}

static void test_late_call(void)                  /* the chains view: finished > late; edge case: the top call timed out first; claim NeverLate */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);
    add(ch, TOP(1, 100, 100));                    /* the top call ends alone */
    CHECK_EQ(o.n, 1);
    CHECK_EQ(o.size[0], 1);
    add(ch, a_call(2, 1, 1, 1, 0, 110, 300));     /* the call inside it ends later: root_open is 0 */
    CHECK_EQ(o.n, 2);
    CHECK_EQ(o.mark[1], CHAIN_LATE);
    CHECK_EQ(o.size[1], 1);
    CHECK_EQ(o.id[1][0], 2);
    CHECK_EQ(chain_kept(ch), 0);                  /* rule KeptIsInsideAnother: nothing waits for a call that is over */
    chain_free(ch);
}

/* ---------------------------------------------------------------- with a tracker */

struct fx { struct tracker *tr; struct chain *ch; struct out o; };

static void fx_call(const struct ms_call *c, void *user) { chain_add(((struct fx *)user)->ch, c); }
static void fx_init(struct fx *f)
{
    memset(f, 0, sizeof(*f));
    f->ch = chain_new(on_tree, &f->o);
    f->tr = tracker_new(fx_call, f);
}
static void fx_done(struct fx *f) { tracker_free(f->tr); chain_free(f->ch); }

static void feed(struct fx *f, enum ms_ev type, double t_ms, int pid, int tid, int64_t rcvid)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = type; e.t_ns = MS(t_ms); e.pid = pid; e.tid = tid; e.rcvid = rcvid;
    tracker_feed(f->tr, &e);
}

/* Thread cpid/ctid sends to spid, and thread stid of spid receives. All on CPU 0. */
static void hop(struct fx *f, double t, int cpid, int ctid, int spid, int stid, int64_t rcvid)
{
    feed(f, MS_RUNNING, t, cpid, ctid, 0);
    feed(f, MS_SMSG, t + 0.1, spid, 0, rcvid);
    feed(f, MS_BLOCKED, t + 0.2, cpid, ctid, 0);
    feed(f, MS_RUNNING, t + 0.3, spid, stid, 0);
    feed(f, MS_RMSG, t + 0.4, spid, 0, rcvid);
}

/* Thread stid of spid answers the call of cpid/ctid. */
static void answer(struct fx *f, double t, int spid, int stid, int cpid, int ctid)
{
    feed(f, MS_RUNNING, t, spid, stid, 0);
    feed(f, MS_REPLY, t + 0.1, cpid, ctid, 0);
    feed(f, MS_READY, t + 0.2, cpid, ctid, 0);
}

/* demo_client > demo_server is open, and demo_server > pipe was made inside it and has ended. */
static void one_kept(struct fx *f)
{
    hop(f, 0, C, 1, S, 1, 1);
    hop(f, 1, S, 1, S2, 1, 2);
    answer(f, 3, S2, 1, S, 1);                    /* the inner call took about 2 ms */
}

static void test_orphan_after_a_gap(void)         /* the chains view: kept > orphan; edge case: events dropped while a tree is half done; claim NeverOrphan */
{
    struct fx f; fx_init(&f);
    one_kept(&f);
    CHECK_EQ(f.o.n, 0);
    CHECK_EQ(chain_kept(f.ch), 1);
    chain_sweep(f.ch, f.tr, MS(4));               /* the top call is open: it goes on waiting */
    CHECK_EQ(f.o.n, 0);

    feed(&f, MS_GAP, 5, 0, 0, 0);                 /* the tracker forgets the open calls */
    CHECK_EQ(f.o.n, 0);                           /* nothing is said before the next sweep */
    chain_sweep(f.ch, f.tr, MS(6));
    CHECK_EQ(f.o.n, 1);
    CHECK_EQ(f.o.mark[0], CHAIN_ORPHAN);
    CHECK_EQ(f.o.size[0], 1);
    CHECK_EQ(chain_kept(f.ch), 0);
    chain_sweep(f.ch, f.tr, MS(7));               /* rule PrintedOnce */
    CHECK_EQ(f.o.n, 1);
    fx_done(&f);
}

static void test_early_after_five_seconds(void)   /* the chains view: kept > early; edge case: a top call open for minutes */
{
    struct fx f; fx_init(&f);
    one_kept(&f);
    chain_sweep(f.ch, f.tr, MS(5000));            /* kept for a little less than 5 s */
    CHECK_EQ(f.o.n, 0);
    chain_sweep(f.ch, f.tr, MS(5004));
    CHECK_EQ(f.o.n, 1);
    CHECK_EQ(f.o.mark[0], CHAIN_EARLY);
    CHECK_EQ(f.o.size[0], 1);
    uint64_t inner_id = f.o.id[0][0];
    CHECK_EQ(chain_kept(f.ch), 0);

    answer(&f, 60000, S, 1, C, 1);                /* a minute later the top call ends */
    CHECK_EQ(f.o.n, 2);
    CHECK_EQ(f.o.mark[1], CHAIN_TREE);
    CHECK_EQ(f.o.size[1], 1);                     /* the inner call does not print again */
    CHECK(f.o.id[1][0] != inner_id);
    CHECK(f.o.inner[1][0] > MS(1.5) && f.o.inner[1][0] < MS(2.5));   /* but its time still counts as spent inside */
    CHECK_EQ(f.o.calls, 2);
    fx_done(&f);
}

static void test_early_call_is_missing_from_its_tree(void)   /* a call whose parent went out early still has its place */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);
    add(ch, INNER(2, 1, 1, 1, 100, 900));         /* ends at 1.0 s */
    add(ch, INNER(4, 2, 1, 2, 5400, 100));        /* made inside 2 as the trace has it, ends at 5.5 s */
    add(ch, INNER(3, 1, 1, 1, 5450, 150));        /* ends at 5.6 s */
    chain_sweep(ch, NULL, MS(6200));              /* no tracker: only the time is looked at */
    CHECK_EQ(o.n, 1);
    CHECK_EQ(o.mark[0], CHAIN_EARLY);
    CHECK_EQ(o.id[0][0], 2);
    CHECK_EQ(chain_kept(ch), 2);

    add(ch, TOP(1, 50, 7000));
    CHECK_EQ(o.n, 2);
    CHECK_EQ(o.size[1], 3);
    CHECK_EQ(o.id[1][0], 1);
    CHECK_EQ(o.id[1][1], 3);                      /* inside the top call, and it is there */
    CHECK_EQ(o.id[1][2], 4);                      /* its parent is not in the tree: after the others */
    CHECK_EQ(o.inner[1][0], MS(900 + 150));       /* call 2 went out early and still counts */
    CHECK_EQ(o.calls, 4);
    chain_free(ch);
}

static void test_cap_of_4096(void)                /* the chains view: kept > early, by the count */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);
    for (int i = 0; i < CHAIN_MAX; i++) add(ch, INNER((uint64_t)(10 + i), 1, 1, 1, 100 + i, 1));
    CHECK_EQ(o.n, 0);
    CHECK_EQ(chain_kept(ch), CHAIN_MAX);
    add(ch, INNER(9000, 1, 1, 1, 9000, 1));       /* one too many: the oldest goes */
    CHECK_EQ(o.n, 1);
    CHECK_EQ(o.mark[0], CHAIN_EARLY);
    CHECK_EQ(o.id[0][0], 10);
    CHECK_EQ(chain_kept(ch), CHAIN_MAX);
    chain_free(ch);                               /* with calls still kept: no leak */
}

static void test_flush_at_the_end(void)           /* at the end: the trace ends with a tree half done */
{
    struct out o = { 0 };
    struct chain *ch = chain_new(on_tree, &o);
    add(ch, INNER(3, 2, 1, 2, 120, 6));
    add(ch, INNER(2, 1, 1, 1, 110, 50));
    chain_flush(ch);
    CHECK_EQ(o.n, 2);                             /* each alone, in the order they ended */
    CHECK_EQ(o.mark[0], CHAIN_EARLY);
    CHECK_EQ(o.id[0][0], 3);
    CHECK_EQ(o.mark[1], CHAIN_EARLY);
    CHECK_EQ(o.id[1][0], 2);
    CHECK_EQ(o.inner[1][0], MS(6));               /* call 3 was made inside call 2 */
    CHECK_EQ(chain_kept(ch), 0);
    chain_flush(ch);
    CHECK_EQ(o.n, 2);
    chain_free(ch);
}

/* ---------------------------------------------------------------- a recorded trace */

#define MAX_ID 4096
struct run {
    struct tracker *tr;
    struct chain   *ch;
    uint64_t        swept_ns;
    unsigned long long in, out, trees, big_trees, alone, twice, bad_order;
    unsigned char   seen[MAX_ID];
};

static void run_tree(const struct chain_node *node, size_t n, enum chain_mark mark, void *user)
{
    struct run *r = user;
    r->out += n;
    if (mark == CHAIN_TREE) { r->trees++; if (n > 1) r->big_trees++; } else r->alone++;
    for (size_t i = 0; i < n; i++) {
        uint64_t id = node[i].call.id;
        if (id < MAX_ID) { if (r->seen[id]) r->twice++; r->seen[id] = 1; }
        if (mark != CHAIN_TREE) continue;
        if (i == 0) { if (node[i].call.parent_id != 0) r->bad_order++; continue; }
        if (node[i].call.root_id != node[0].call.id) r->bad_order++;
        int parent_before = 0;                    /* the call it was made inside comes first */
        for (size_t j = 0; j < i; j++) if (node[j].call.id == node[i].call.parent_id) parent_before = 1;
        if (!parent_before) r->bad_order++;
    }
}

static void run_call(const struct ms_call *c, void *user)
{
    struct run *r = user;
    r->in++;
    chain_add(r->ch, c);
}

static void run_event(const struct ms_event *ev, void *user)
{
    struct run *r = user;
    tracker_feed(r->tr, ev);
    if (ev->t_ns < r->swept_ns || ev->t_ns - r->swept_ns >= MS(250)) {   /* as msgscope does: four times a second of trace */
        r->swept_ns = ev->t_ns;
        chain_sweep(r->ch, r->tr, ev->t_ns);
    }
}

static void run_file(struct run *r, const char *path)
{
    memset(r, 0, sizeof(*r));
    r->ch = chain_new(run_tree, r);
    r->tr = tracker_new(run_call, r);
    struct decoder *d = decoder_new(run_event, r);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f != NULL) {
        static unsigned char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) CHECK_EQ(decoder_feed(d, buf, n), 0);
        fclose(f);
    }
    decoder_finish(d);
    tracker_flush(r->tr);
    chain_flush(r->ch);
    decoder_free(d);
}

static void test_every_call_once(void)            /* rules PrintedOnce and NoLostPrint, on real data */
{
    struct run r;
    run_file(&r, "tests/fixtures/t9a.kev");
    CHECK_EQ(r.in, 467);                          /* what the lines view shows for this trace */
    CHECK_EQ(r.out, 467);
    CHECK_EQ(r.twice, 0);
    CHECK_EQ(r.bad_order, 0);
    CHECK(r.big_trees > 0);                       /* the trace holds real chains: io-usb-otg calls procnto inside a call */
    CHECK_EQ(chain_kept(r.ch), 0);
    tracker_free(r.tr); chain_free(r.ch);

    static const char *const more[] = { "tests/fixtures/t9d.kev", "tests/fixtures/t4.kev", "tests/fixtures/t3e.kev",
                                        "tests/fixtures/t15a.kev", "tests/fixtures/t15b.kev" };
    for (size_t i = 0; i < sizeof(more) / sizeof(more[0]); i++) {     /* a pipeline, dropped events, a killed client, the relay, a deadlock */
        run_file(&r, more[i]);
        CHECK(r.in > 0);
        CHECK_EQ(r.out, r.in);
        CHECK_EQ(r.twice, 0);
        CHECK_EQ(r.bad_order, 0);
        CHECK_EQ(chain_kept(r.ch), 0);
        tracker_free(r.tr); chain_free(r.ch);
    }
}

int main(void)
{
    RUN(test_single_call_is_its_own_tree);
    RUN(test_tree_of_three);
    RUN(test_tree_is_in_start_order);
    RUN(test_late_call);
    RUN(test_orphan_after_a_gap);
    RUN(test_early_after_five_seconds);
    RUN(test_early_call_is_missing_from_its_tree);
    RUN(test_cap_of_4096);
    RUN(test_flush_at_the_end);
    RUN(test_every_call_once);
    return T_DONE("test_chain");
}
