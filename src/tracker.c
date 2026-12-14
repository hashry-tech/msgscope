/*
 * tracker: see tracker.h.
 *
 * It keeps one open entry per client thread, from the send to the end of the
 * call. The rules come from traces recorded on QNX 8.0 (docs/day-one-tests.md,
 * docs/message-types-test.md) and were checked with two TLA+ models
 * (docs/models/MsgScope.tla and docs/models/CallTypes.tla).
 *
 * When the kernel also logs the entry and the exit of MsgSend, a call begins
 * at its entry event, which holds the message type, and is handed out at its
 * exit event, which holds what MsgSend returned. Without those events a call
 * begins at its send and is handed out at its reply.
 *
 * The first rule is: never show a wrong call. When the events do not add up,
 * the call is dropped and counted in `partial`.
 *
 * Calls inside calls (docs/models/Chains.tla). Every call gets an id where it
 * begins. If the thread that begins it holds a client's message at that
 * moment (it received it and has not answered), the new call is linked to
 * that client's call. The link is sure when the thread holds exactly one
 * message and its process works "one message per thread". A process that was
 * seen not to (see mark_process) is marked, and its links are guesses.
 *
 * Deadlocks. The tracker keeps the list of live threads per process. A
 * blocked call is stuck when every live thread of its server is itself the
 * client of a stuck call: nobody is left who could receive or reply. See
 * find_knots.
 */
#include "tracker.h"

#include <stdlib.h>
#include <string.h>

#define BUCKETS   256
#define MAX_CPUS  64
#define MAX_DEPTH 16      /* a call deeper than this in a chain starts again as a top call */

/*
 * PH_SENT      the message is sent; the server has not received it
 * PH_RECEIVED  the server has it
 * PH_CALLING   the thread has entered MsgSend (the entry event), and no message is sent yet
 * PH_ANSWERED  the reply is in; the call waits for the exit event, which holds its result code
 *
 * The last two only exist for calls that began with an entry event.
 */
enum phase { PH_SENT, PH_RECEIVED, PH_CALLING, PH_ANSWERED };

struct entry {
    struct entry *next;
    int           cpid, ctid;      /* the client thread: the key */
    int           spid, stid;      /* the server; stid is 0 until a thread receives */
    int64_t       rcvid;
    enum phase    phase;
    int           exact;           /* the call began with an entry event: its type is known, and it waits for its exit */
    unsigned      mtype, msub;     /* the message's type and subtype, when exact */
    int           leaving;         /* the client woke up with no reply seen; the end is not known yet */
    int           dead;            /* the client thread is dead; kept only in case its last reply still comes */
    int           phantom;         /* not a call at all: a dead thread that may get a reply with no send (exec) */
    enum ms_result answer;         /* PH_ANSWERED: how the server ended it */
    uint64_t      t_send, t_recv, t_leave, t_end;   /* t_end: PH_ANSWERED, the time of the reply */
    uint64_t      id;              /* the call's number; 0 for an entry that is not a call (phantom) */
    uint64_t      parent_id;       /* the call this one was made inside; 0 for none */
    uint64_t      root_id;         /* the top call of its chain; its own id when it has no parent */
    int           depth;           /* 0 for a top call */
    int           guess;           /* the parent is not sure */
    int           handed;          /* another thread answered than the one that received */
    int           stuck, knot;     /* scratch of find_knots(): only valid right after it ran */
};

/* A live thread. It is here from its first thread event until it is dead. */
struct thr {
    struct thr *next;
    int         pid, tid;
};

struct runner { int known, pid, tid; };

struct tracker {
    ms_call_cb       cb;
    void            *user;
    struct entry    *bucket[BUCKETS];
    struct runner    cpu[MAX_CPUS];   /* which thread runs on each CPU, when we know */
    struct ms_counts counts;
    uint64_t         now;             /* the time of the newest event */
    uint64_t         next_id;         /* the id the last call got; it never goes back */
    int             *marked;          /* processes seen not to work one message per thread */
    size_t           n_marked, cap_marked;
    struct thr      *thread[BUCKETS]; /* the live threads */
};

static unsigned hash(int pid, int tid)
{
    return ((unsigned)pid * 31u + (unsigned)tid) % BUCKETS;
}

static struct entry **find_slot(struct tracker *tr, int pid, int tid)
{
    struct entry **pp = &tr->bucket[hash(pid, tid)];
    while (*pp != NULL && !((*pp)->cpid == pid && (*pp)->ctid == tid))
        pp = &(*pp)->next;
    return pp;
}

static struct entry *find(struct tracker *tr, int pid, int tid)
{
    return *find_slot(tr, pid, tid);
}

static void drop(struct tracker *tr, int pid, int tid)
{
    struct entry **pp = find_slot(tr, pid, tid);
    struct entry  *e = *pp;
    if (e == NULL) return;
    *pp = e->next;
    free(e);
}

static const struct entry *find_by_id(const struct tracker *tr, uint64_t id)
{
    if (id == 0) return NULL;
    for (int b = 0; b < BUCKETS; b++)
        for (const struct entry *e = tr->bucket[b]; e != NULL; e = e->next)
            if (e->id == id) return e;
    return NULL;
}

/* ---- processes that do not work "one message per thread" */

static int is_marked(const struct tracker *tr, int pid)
{
    for (size_t i = 0; i < tr->n_marked; i++)
        if (tr->marked[i] == pid) return 1;
    return 0;
}

/*
 * Marks a process. It is marked when msgscope has seen one of three things:
 *   1. a reply logged while another thread of the server ran than the one
 *      that received the message: the server passes messages between threads
 *   2. a thread that received a message while it still held one
 *   3. a thread that answered a call msgscope never saw start, while it held
 *      one msgscope did see: it held two, and one of them from before
 * From then on a link made by a thread of that process is a guess. The mark
 * goes when the process ends, and all marks go when events were dropped.
 */
static void mark_process(struct tracker *tr, int pid)
{
    if (is_marked(tr, pid)) return;
    if (tr->n_marked == tr->cap_marked) {
        size_t cap = tr->cap_marked != 0 ? tr->cap_marked * 2 : 16;
        int   *m = realloc(tr->marked, cap * sizeof(*m));
        if (m == NULL) return;
        tr->marked = m;
        tr->cap_marked = cap;
    }
    tr->marked[tr->n_marked++] = pid;
}

static void unmark_process(struct tracker *tr, int pid)
{
    for (size_t i = 0; i < tr->n_marked; i++)
        if (tr->marked[i] == pid) { tr->marked[i] = tr->marked[--tr->n_marked]; return; }
}

/* Does this server thread hold x's message? It received it and the call is
 * still open. A call whose client is dead, or awake with no reply seen, does
 * not count: nothing says the server still works on it. */
static int held_by(const struct entry *x, int pid, int tid)
{
    return x->phase == PH_RECEIVED && !x->dead && !x->phantom && !x->leaving && x->spid == pid && x->stid == tid;
}

/* How many messages the thread holds. *newest is the one it received last. */
static int holds(struct tracker *tr, int pid, int tid, const struct entry *but, struct entry **newest)
{
    int n = 0;
    if (newest != NULL) *newest = NULL;
    if (tid == 0) return 0;
    for (int b = 0; b < BUCKETS; b++)
        for (struct entry *x = tr->bucket[b]; x != NULL; x = x->next) {
            if (x == but || !held_by(x, pid, tid)) continue;
            n++;
            if (newest != NULL && (*newest == NULL || x->t_recv > (*newest)->t_recv ||
                                   (x->t_recv == (*newest)->t_recv && x->id > (*newest)->id)))
                *newest = x;
        }
    return n;
}

/* A new call begins in e's thread: it gets its id, and its place in a chain.
 * No message held: a top call. One: that call is the parent. Several: the one
 * received last, as a guess. */
static void link_to_holder(struct tracker *tr, struct entry *e)
{
    struct entry *parent;
    int n = holds(tr, e->cpid, e->ctid, e, &parent);

    e->id = ++tr->next_id;
    e->parent_id = 0;
    e->root_id = e->id;
    e->depth = 0;
    e->guess = 0;
    if (n == 0 || parent->id == 0 || parent->depth >= MAX_DEPTH) return;
    e->parent_id = parent->id;
    e->root_id = parent->root_id;
    e->depth = parent->depth + 1;
    e->guess = n > 1 || is_marked(tr, e->cpid);
}

/* The thread running on this CPU answered a call msgscope has no start for.
 * If it holds a message msgscope did see, it held two at once: sign 3. */
static void unseen_reply(struct tracker *tr, int cpu);

/* Hands out the call and removes its entry. `exit` is the exit event of
 * MsgSend, which holds the result code, or NULL when that event was not seen. */
static void finish(struct tracker *tr, struct entry *e, enum ms_result result, uint64_t t_end, const struct ms_event *exit)
{
    struct ms_call c;
    memset(&c, 0, sizeof(c));
    c.cpid = e->cpid; c.ctid = e->ctid; c.spid = e->spid; c.stid = e->stid;
    c.t_send = e->t_send; c.t_recv = e->t_recv; c.t_end = t_end;
    c.result = result;
    if (e->exact) { c.has_type = 1; c.mtype = e->mtype; c.msub = e->msub; }
    if (exit != NULL) {
        c.has_code = 1;
        c.err = exit->err;
        c.status = exit->err == 0 ? exit->status : 0;
    }
    c.id = e->id; c.parent_id = e->parent_id; c.root_id = e->root_id;
    c.depth = e->depth; c.guess = e->guess; c.handed = e->handed;
    c.root_open = e->root_id != e->id && find_by_id(tr, e->root_id) != NULL;
    drop(tr, e->cpid, e->ctid);          /* before the callback: e is no longer used below */
    tr->counts.calls++;
    if (tr->cb != NULL) tr->cb(&c, tr->user);
}

static int is_blocked(const struct entry *e)
{
    return e->phase == PH_SENT || e->phase == PH_RECEIVED;
}

/* An answered call whose exit event will not come: it is complete but for its
 * result code, so it is shown the way msgscope shows a call without one. */
static void finish_answered(struct tracker *tr, struct entry *e)
{
    finish(tr, e, e->answer, e->t_end, NULL);
}

/* The thread starts a new call while it still has an entry. */
static void retire(struct tracker *tr, struct entry *e)
{
    if (e->phase == PH_ANSWERED)
        finish_answered(tr, e);          /* the old call had its reply; only its exit event went missing */
    else if (e->leaving)
        finish(tr, e, MS_UNBLOCKED, e->t_leave, NULL);   /* it woke up with no reply: the old call ended then */
    else
        drop(tr, e->cpid, e->ctid);      /* an old call whose end we never saw */
}

/* Hands out every answered call. */
static void flush_answered(struct tracker *tr)
{
    for (int b = 0; b < BUCKETS; b++) {
        struct entry *e = tr->bucket[b];
        while (e != NULL) {
            if (e->phase == PH_ANSWERED) {
                finish_answered(tr, e);  /* removes e from this chain */
                e = tr->bucket[b];       /* the chain changed: start it again */
            } else {
                e = e->next;
            }
        }
    }
}

static void clear_all(struct tracker *tr)
{
    for (int b = 0; b < BUCKETS; b++) {
        struct entry *e = tr->bucket[b];
        while (e != NULL) {
            struct entry *next = e->next;
            free(e);
            e = next;
        }
        tr->bucket[b] = NULL;
    }
}

static const struct runner *runner_on(const struct tracker *tr, int cpu)
{
    if (cpu < 0 || cpu >= MAX_CPUS || !tr->cpu[cpu].known) return NULL;
    return &tr->cpu[cpu];
}

static void unseen_reply(struct tracker *tr, int cpu)
{
    const struct runner *r = runner_on(tr, cpu);
    if (r != NULL && holds(tr, r->pid, r->tid, NULL, NULL) > 0) mark_process(tr, r->pid);
}

/* The thread no longer runs anywhere we know of. */
static void not_running(struct tracker *tr, int pid, int tid)
{
    for (int i = 0; i < MAX_CPUS; i++)
        if (tr->cpu[i].known && tr->cpu[i].pid == pid && tr->cpu[i].tid == tid)
            tr->cpu[i].known = 0;
}

/* ---- the live threads. Hashed by process and thread: most trace events are
 * thread states, and each one looks its thread up here. Walking one process's
 * threads means walking the whole table, which only the deadlock check does. */

static struct thr **thread_slot(struct tracker *tr, int pid, int tid)
{
    struct thr **pp = &tr->thread[hash(pid, tid)];
    while (*pp != NULL && !((*pp)->pid == pid && (*pp)->tid == tid))
        pp = &(*pp)->next;
    return pp;
}

static void thread_seen(struct tracker *tr, int pid, int tid)
{
    struct thr **pp = thread_slot(tr, pid, tid);
    if (*pp != NULL) return;
    struct thr *t = calloc(1, sizeof(*t));
    if (t == NULL) return;
    t->pid = pid; t->tid = tid;
    *pp = t;
}

static void thread_gone(struct tracker *tr, int pid, int tid)
{
    struct thr **pp = thread_slot(tr, pid, tid);
    struct thr  *t = *pp;
    if (t == NULL) return;
    *pp = t->next;
    free(t);
}

static void threads_gone(struct tracker *tr, int pid)
{
    for (int b = 0; b < BUCKETS; b++) {
        struct thr **pp = &tr->thread[b];
        while (*pp != NULL) {
            struct thr *t = *pp;
            if (t->pid != pid) { pp = &t->next; continue; }
            *pp = t->next;
            free(t);
        }
    }
}

static void threads_clear(struct tracker *tr)
{
    for (int b = 0; b < BUCKETS; b++) {
        struct thr *t = tr->thread[b];
        while (t != NULL) {
            struct thr *next = t->next;
            free(t);
            t = next;
        }
        tr->thread[b] = NULL;
    }
}

/* ---- deadlocks */

/* A call that "blocked now" shows: blocked, its client alive and not awake. */
static int is_open(const struct entry *e)
{
    return !e->leaving && !e->dead && is_blocked(e);
}

/* Can this server still take a message or answer one? Yes when one of its
 * live threads is not the client of a stuck call. Also yes when no thread of
 * it is known: then nothing says that they are all stuck. */
static int server_can_move(struct tracker *tr, int pid)
{
    int known = 0;
    for (int b = 0; b < BUCKETS; b++)
        for (const struct thr *t = tr->thread[b]; t != NULL; t = t->next) {
            if (t->pid != pid) continue;
            known = 1;
            const struct entry *e = find(tr, pid, t->tid);
            if (e == NULL || !e->stuck) return 1;
        }
    return !known;
}

/* The oldest stuck call that has no knot number yet. */
static struct entry *oldest_loose(struct tracker *tr)
{
    struct entry *best = NULL;
    for (int b = 0; b < BUCKETS; b++)
        for (struct entry *e = tr->bucket[b]; e != NULL; e = e->next)
            if (e->stuck && e->knot == 0 &&
                (best == NULL || e->t_send < best->t_send || (e->t_send == best->t_send && e->id < best->id)))
                best = e;
    return best;
}

/*
 * Works out which open calls are stuck, and gives each group of them that
 * hangs together a knot number, from 1, the knot with the oldest call first.
 *
 * Start with every open call. Take away each call whose server can still
 * move. That frees the client of that call, which may let another server
 * move, so go round until nothing changes. What is left can never end by
 * itself: every thread that could receive or reply is waiting inside the set.
 *
 * A reply-blocked call is judged the same way as a send-blocked one, by all
 * threads of the server and not only by the one that received. A server may
 * pass the message to another thread, and the trace does not show that
 * (finding F2 of the Chains model: a loop of blocked threads is no deadlock while one
 * thread of a server is free).
 */
static void find_knots(struct tracker *tr)
{
    size_t stuck = 0;
    for (int b = 0; b < BUCKETS; b++)
        for (struct entry *e = tr->bucket[b]; e != NULL; e = e->next) {
            e->stuck = is_open(e);
            e->knot = 0;
            stuck += (size_t)e->stuck;
        }
    if (stuck == 0) return;

    for (int changed = 1; changed; ) {
        changed = 0;
        for (int b = 0; b < BUCKETS; b++)
            for (struct entry *e = tr->bucket[b]; e != NULL; e = e->next)
                if (e->stuck && server_can_move(tr, e->spid)) { e->stuck = 0; changed = 1; }
    }

    /* Two stuck calls hang together when the client of one is a thread of the
     * server the other waits on. A knot is all that hangs together. */
    int knots = 0;
    for (struct entry *first = oldest_loose(tr); first != NULL; first = oldest_loose(tr)) {
        first->knot = ++knots;
        for (int grew = 1; grew; ) {
            grew = 0;
            for (int b = 0; b < BUCKETS; b++)
                for (struct entry *e = tr->bucket[b]; e != NULL; e = e->next) {
                    if (!e->stuck || e->knot != 0) continue;
                    for (int b2 = 0; b2 < BUCKETS && e->knot == 0; b2++)
                        for (const struct entry *k = tr->bucket[b2]; k != NULL; k = k->next)
                            if (k->knot == knots && (k->cpid == e->spid || e->cpid == k->spid)) { e->knot = knots; grew = 1; break; }
                }
        }
    }
}

struct tracker *tracker_new(ms_call_cb cb, void *user)
{
    struct tracker *tr = calloc(1, sizeof(*tr));
    if (tr == NULL) return NULL;
    tr->cb = cb;
    tr->user = user;
    return tr;
}

void tracker_free(struct tracker *tr)
{
    if (tr == NULL) return;
    clear_all(tr);
    threads_clear(tr);
    free(tr->marked);
    free(tr);
}

/* Adds an empty entry for a client thread that has none. */
static struct entry *add(struct tracker *tr, int pid, int tid)
{
    struct entry *e = calloc(1, sizeof(*e));
    if (e == NULL) return NULL;
    e->cpid = pid; e->ctid = tid;
    struct entry **head = &tr->bucket[hash(pid, tid)];
    e->next = *head;
    *head = e;
    return e;
}

/* The entry of MsgSend: the thread running on that CPU begins a call. No
 * message is sent yet, and none may ever be (a bad connection id). */
static void on_enter(struct tracker *tr, const struct ms_event *ev)
{
    const struct runner *r = runner_on(tr, ev->cpu);
    if (r == NULL) return;               /* we do not know who it is: do not guess */

    struct entry *e = find(tr, r->pid, r->tid);
    if (e != NULL) retire(tr, e);

    e = add(tr, r->pid, r->tid);
    if (e == NULL) return;
    e->phase = PH_CALLING;
    e->exact = 1;
    e->mtype = ev->mtype;
    e->msub = ev->msub;
    link_to_holder(tr, e);               /* the call begins here: its id, and the call it is made inside */
}

/* SND_MESSAGE: the thread running on that CPU starts a call to the server ev->pid. */
static void on_send(struct tracker *tr, const struct ms_event *ev)
{
    const struct runner *r = runner_on(tr, ev->cpu);
    if (r == NULL) return;               /* we do not know who sent: do not guess */

    struct entry *e = find(tr, r->pid, r->tid);
    if (e != NULL && e->phase == PH_CALLING) {
        /* The send that belongs to the entry event just before it. The
         * entry is kept per thread, so it is found even when the thread
         * moved to another CPU in between. */
    } else {
        /* No entry event: types are off, or the call began before they were on. */
        if (e != NULL) retire(tr, e);
        e = add(tr, r->pid, r->tid);
        if (e == NULL) return;
        link_to_holder(tr, e);           /* the call begins here */
    }
    e->spid = ev->pid;
    e->rcvid = ev->rcvid;
    e->phase = PH_SENT;
    e->t_send = ev->t_ns;
}

/* REC_MESSAGE: the server ev->pid received the message with this rcvid. */
static void on_receive(struct tracker *tr, const struct ms_event *ev)
{
    struct entry *best = NULL;
    for (int b = 0; b < BUCKETS; b++)
        for (struct entry *e = tr->bucket[b]; e != NULL; e = e->next)
            if (e->phase == PH_SENT && e->spid == ev->pid && e->rcvid == ev->rcvid)
                if (best == NULL || e->t_send < best->t_send)
                    best = e;            /* rcvid is unique inside one server; the oldest if not */
    if (best == NULL) return;

    best->phase = PH_RECEIVED;
    best->t_recv = ev->t_ns;
    const struct runner *r = runner_on(tr, ev->cpu);
    if (r != NULL && r->pid == best->spid) {
        best->stid = r->tid;
        /* Sign 2: the thread takes a message while it still holds one. */
        if (holds(tr, best->spid, best->stid, best, NULL) > 0) mark_process(tr, best->spid);
    }
}

/* REPLY_MESSAGE or MSG_ERROR to the client thread ev->pid, ev->tid. */
static void on_reply(struct tracker *tr, const struct ms_event *ev, enum ms_result result)
{
    struct entry *e = find(tr, ev->pid, ev->tid);
    if (e == NULL) {
        tr->counts.partial++;            /* a call that started before we did, or one we lost */
        tr->counts.no_start++;
        unseen_reply(tr, ev->cpu);
        return;
    }
    if (e->phantom) {
        /* A reply to a dead thread that sent nothing: the process manager
         * starting the new program after an exec. Not a call. */
        drop(tr, ev->pid, ev->tid);
        return;
    }
    if (!is_blocked(e)) {
        /* A reply to a thread that has sent nothing yet, or that already
         * has its reply: it belongs to a call we did not see. */
        if (e->phase == PH_ANSWERED) finish_answered(tr, e);
        else                         drop(tr, ev->pid, ev->tid);
        tr->counts.partial++;
        tr->counts.no_start++;
        unseen_reply(tr, ev->cpu);
        return;
    }
    /* A reply is logged while the replying thread runs. If we know that
     * thread and it is not in the server we have for this call, the reply
     * belongs to a call we did not see. */
    const struct runner *r = runner_on(tr, ev->cpu);
    if (r != NULL && r->pid != e->spid) {
        drop(tr, ev->pid, ev->tid);
        tr->counts.partial++;
        tr->counts.wrong_server++;
        unseen_reply(tr, ev->cpu);
        return;
    }
    if (e->stid == 0 && r != NULL) e->stid = r->tid;
    if (r != NULL && e->stid != 0 && r->tid != e->stid && !e->handed) {
        /* Sign 1: another thread answers than the one that received. The
         * server passed the message on, and the trace did not show when. So
         * the calls the receiving thread made "inside" this one are guesses:
         * those still open are marked here, and `handed` tells whoever shows
         * the ones that already ended. */
        e->handed = 1;
        mark_process(tr, e->spid);
        for (int b = 0; b < BUCKETS; b++)
            for (struct entry *x = tr->bucket[b]; x != NULL; x = x->next)
                if (x->parent_id == e->id) x->guess = 1;
    }
    if (e->exact && !e->dead) {
        /* The call began with an entry event, so an exit event will follow
         * when the client runs again, and that holds the result code. Keep
         * the call until then. (A dead thread logs no exit.) */
        e->phase = PH_ANSWERED;
        e->answer = result;
        e->t_end = ev->t_ns;
        e->leaving = 0;
        return;
    }
    finish(tr, e, result, ev->t_ns, NULL);
}

/* The exit of MsgSend, in the thread running on that CPU: the end of its call. */
static void on_exit(struct tracker *tr, const struct ms_event *ev)
{
    const struct runner *r = runner_on(tr, ev->cpu);
    if (r == NULL) return;               /* we do not know whose exit this is: do not guess */

    struct entry *e = find(tr, r->pid, r->tid);
    if (e == NULL || e->dead) return;    /* a call that was shown at its reply, or began before we did */

    switch (e->phase) {
    case PH_ANSWERED:
        finish(tr, e, e->answer, e->t_end, ev);
        break;
    case PH_CALLING:
        /* MsgSend returned and no message was ever sent: not a call. */
        drop(tr, r->pid, r->tid);
        tr->counts.never_sent++;
        break;
    case PH_SENT:
    case PH_RECEIVED:
        if (ev->err != 0) {
            /* MsgSend failed and no reply was seen: a timeout while
             * send-blocked, or the server died. The call ended when the
             * thread woke up, if we saw that; else here. */
            finish(tr, e, MS_UNBLOCKED, e->leaving ? e->t_leave : ev->t_ns, ev);
        } else if (e->exact) {
            /* It worked, yet we saw no reply: events are missing. */
            drop(tr, r->pid, r->tid);
            tr->counts.partial++;
            tr->counts.bad_order++;
        }
        break;
    }
}

void tracker_feed(struct tracker *tr, const struct ms_event *ev)
{
    struct entry *e;

    if (ev->t_ns > tr->now) tr->now = ev->t_ns;

    /* A dead thread does nothing more. If its id shows up in a thread state
     * again, that is a new thread: a new thread is logged as ready before it
     * is logged as created. Whatever we kept for the dead one is dropped. */
    if (ev->type == MS_RUNNING || ev->type == MS_READY || ev->type == MS_BLOCKED || ev->type == MS_OTHER_STATE) {
        e = find(tr, ev->pid, ev->tid);
        if (e != NULL && e->dead) drop(tr, ev->pid, ev->tid);
    }

    /* The live threads. A trace begins with a state for every thread there
     * is, so the list is whole from the start. Dropped events do not empty it. */
    if (ev->type == MS_RUNNING || ev->type == MS_READY || ev->type == MS_BLOCKED || ev->type == MS_OTHER_STATE || ev->type == MS_CREATED)
        thread_seen(tr, ev->pid, ev->tid);
    else if (ev->type == MS_DEAD)
        thread_gone(tr, ev->pid, ev->tid);
    else if (ev->type == MS_PROC_GONE)
        threads_gone(tr, ev->pid);

    switch (ev->type) {
    case MS_RUNNING:
        not_running(tr, ev->pid, ev->tid);            /* it may have moved from another CPU */
        if (ev->cpu >= 0 && ev->cpu < MAX_CPUS) {
            tr->cpu[ev->cpu].known = 1;
            tr->cpu[ev->cpu].pid = ev->pid;
            tr->cpu[ev->cpu].tid = ev->tid;
        }
        break;

    case MS_READY:
        not_running(tr, ev->pid, ev->tid);
        e = find(tr, ev->pid, ev->tid);
        if (e != NULL && is_blocked(e) && e->exact) {
            /* The call began with an entry event, so its exit event will
             * say when and how it ends. Only note the time: if MsgSend then
             * fails, the call ended at the last wake-up before it. */
            e->leaving = 1;
            e->t_leave = ev->t_ns;
        } else if (e != NULL && !e->leaving && is_blocked(e)) {
            /* Awake with no reply seen. This is NOT yet the end: on a channel
             * with the unblock flag the thread only pulses the server and
             * blocks again. What the thread does next decides. */
            e->leaving = 1;
            e->t_leave = ev->t_ns;
        }
        break;

    case MS_BLOCKED:
        not_running(tr, ev->pid, ev->tid);
        e = find(tr, ev->pid, ev->tid);
        if (e != NULL && e->leaving)
            e->leaving = 0;              /* blocked again with no new send: the same call is still open */
        break;

    case MS_OTHER_STATE:
        not_running(tr, ev->pid, ev->tid);
        e = find(tr, ev->pid, ev->tid);
        if (e == NULL) break;
        if (e->phase == PH_CALLING) break;            /* still inside MsgSend, before the send */
        if (e->phase == PH_ANSWERED) {
            finish_answered(tr, e);                   /* it went on with no exit event seen */
        } else if (e->exact) {
            /* Still inside MsgSend: the exit event is the end, not this.
             * While a child process is spawned, the kernel wakes the
             * calling thread and it waits on a mutex before its reply
             * comes. */
        } else if (e->leaving) {
            finish(tr, e, MS_UNBLOCKED, e->t_leave, NULL);  /* it went on to something else: no reply came */
        } else {
            drop(tr, ev->pid, ev->tid);  /* a blocked client cannot do this without waking: events are missing */
            tr->counts.partial++;
            tr->counts.bad_order++;
        }
        break;

    case MS_DEAD:
        not_running(tr, ev->pid, ev->tid);
        e = find(tr, ev->pid, ev->tid);
        if (e == NULL) {
            /* Dead with no call open. On an exec the thread is marked dead,
             * the new program is loaded, and the process manager then logs
             * a reply to this thread with no send before it (seen in every
             * recorded trace). Remember the thread, so that reply is not
             * counted as a call we failed to follow. */
            e = add(tr, ev->pid, ev->tid);
            if (e != NULL) { e->dead = 1; e->phantom = 1; e->phase = PH_RECEIVED; }
            break;
        }
        if (e->phase == PH_CALLING) {
            /* It died inside MsgSend before anything was sent: no call is open. */
            e->dead = 1; e->phantom = 1; e->phase = PH_RECEIVED; e->exact = 0;
            break;
        }
        if (e->phase == PH_ANSWERED)  finish_answered(tr, e);   /* a dead thread logs no exit */
        else if (e->leaving)          finish(tr, e, MS_UNBLOCKED, e->t_leave, NULL);
        else                          e->dead = 1;
        /* A call still open when the thread dies stays, hidden from
         * "blocked now", in case its reply still comes. The end of the
         * process, or a new thread with the same id, removes it. */
        break;

    case MS_CREATED:
        not_running(tr, ev->pid, ev->tid);
        e = find(tr, ev->pid, ev->tid);
        if (e != NULL && e->phase == PH_ANSWERED) finish_answered(tr, e);
        else                                      drop(tr, ev->pid, ev->tid);   /* a new thread starts clean */
        break;

    case MS_SMSG:
        on_send(tr, ev);
        break;

    case MS_RMSG:
        on_receive(tr, ev);
        break;

    case MS_REPLY:
        on_reply(tr, ev, MS_REPLIED);
        break;

    case MS_ERROR:
        on_reply(tr, ev, MS_STATUS);
        break;

    case MS_PROC_GONE:
        unmark_process(tr, ev->pid);                  /* a new program with this id starts clean */
        for (int i = 0; i < MAX_CPUS; i++)
            if (tr->cpu[i].known && tr->cpu[i].pid == ev->pid)
                tr->cpu[i].known = 0;
        for (int b = 0; b < BUCKETS; b++) {
            struct entry **pp = &tr->bucket[b];
            while (*pp != NULL) {
                struct entry *x = *pp;
                if (x->cpid != ev->pid) { pp = &x->next; continue; }
                if (x->phase == PH_ANSWERED) {
                    finish_answered(tr, x);                     /* removes x from this chain */
                    pp = &tr->bucket[b];                        /* the chain changed: start it again */
                } else if (x->leaving) {
                    finish(tr, x, MS_UNBLOCKED, x->t_leave, NULL);
                    pp = &tr->bucket[b];
                } else {
                    *pp = x->next;
                    free(x);
                }
            }
        }
        break;

    case MS_GAP:
        /* Events are missing. Any open call may have ended, or been replaced
         * by another, without us seeing it. Forget them all. A call that
         * already had its reply is complete: it is shown first, without the
         * result code its lost exit event would have given. */
        flush_answered(tr);
        clear_all(tr);
        memset(tr->cpu, 0, sizeof(tr->cpu));
        tr->n_marked = 0;                             /* the end of a marked process may be among what was lost */
        tr->counts.gaps++;
        tr->counts.lost += ev->dropped;
        break;

    case MS_KSEND:
        on_enter(tr, ev);
        break;

    case MS_KEXIT:
        on_exit(tr, ev);
        break;

    case MS_PROC_NEW:
    case MS_PROC_NAME:
    case MS_THREAD_NAME:
        break;                           /* names are kept by names.c */
    }
}

void tracker_flush(struct tracker *tr)
{
    flush_answered(tr);
}

const struct ms_counts *tracker_counts(const struct tracker *tr)
{
    return &tr->counts;
}

int tracker_has(const struct tracker *tr, uint64_t id)
{
    return find_by_id(tr, id) != NULL;
}

size_t tracker_threads(const struct tracker *tr, int pid)
{
    size_t n = 0;
    for (int b = 0; b < BUCKETS; b++)
        for (const struct thr *t = tr->thread[b]; t != NULL; t = t->next)
            if (pid == 0 || t->pid == pid) n++;
    return n;
}

uint64_t tracker_now(const struct tracker *tr)
{
    return tr->now;
}

size_t tracker_open(const struct tracker *tr, struct ms_open *out, size_t max)
{
    size_t n = 0;
    /* The knot numbers are worked out for this look. They are scratch in the
     * entries, and change nothing a caller can see but what is copied out here. */
    if (out != NULL && max > 0) find_knots((struct tracker *)tr);
    for (int b = 0; b < BUCKETS; b++) {
        for (const struct entry *e = tr->bucket[b]; e != NULL; e = e->next) {
            if (!is_open(e)) continue;
            if (out != NULL && n < max) {
                out[n].cpid = e->cpid; out[n].ctid = e->ctid;
                out[n].spid = e->spid; out[n].stid = e->stid;
                out[n].t_send = e->t_send; out[n].t_recv = e->t_recv;
                out[n].received = e->phase == PH_RECEIVED;
                out[n].id = e->id; out[n].parent_id = e->parent_id; out[n].root_id = e->root_id;
                out[n].knot = e->knot;
            }
            n++;
        }
    }
    return n;
}
