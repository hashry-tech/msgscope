/*
 * Tests for the tracker and the process names.
 *
 * Runs on any machine: make host-test
 *
 * The event sequences are copied from traces recorded on QNX 8.0 in the
 * day-one tests (docs/day-one-tests.md). Tests named test_f<n>_... replay the
 * trace of a model-check finding, step for step.
 */
#include "t.h"
#include "../src/tracker.h"
#include "../src/names.h"

#define MS(x) ((uint64_t)((x) * 1000000.0))

enum { C = 2502680, S = 2441238, C2 = 2805784, S2 = 143370, OTHER = 999 };

struct fx {
    struct tracker *tr;
    struct ms_call  call[400];
    int             n;
};

static void on_call(const struct ms_call *c, void *user)
{
    struct fx *f = user;
    if (f->n < 400) f->call[f->n] = *c;
    f->n++;
}

static void fx_init(struct fx *f) { memset(f, 0, sizeof(*f)); f->tr = tracker_new(on_call, f); }
static void fx_done(struct fx *f) { tracker_free(f->tr); }

static void feed(struct fx *f, enum ms_ev type, double t_ms, int cpu, int pid, int tid, int64_t rcvid, uint32_t dropped)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = type; e.t_ns = MS(t_ms); e.cpu = cpu; e.pid = pid; e.tid = tid; e.rcvid = rcvid; e.dropped = dropped;
    tracker_feed(f->tr, &e);
}

static void running(struct fx *f, double t, int cpu, int pid, int tid) { feed(f, MS_RUNNING, t, cpu, pid, tid, 0, 0); }
static void ready(struct fx *f, double t, int pid, int tid)            { feed(f, MS_READY, t, 0, pid, tid, 0, 0); }
static void blocked(struct fx *f, double t, int pid, int tid)          { feed(f, MS_BLOCKED, t, 0, pid, tid, 0, 0); }
static void other(struct fx *f, double t, int pid, int tid)            { feed(f, MS_OTHER_STATE, t, 0, pid, tid, 0, 0); }
static void dead(struct fx *f, double t, int pid, int tid)             { feed(f, MS_DEAD, t, 0, pid, tid, 0, 0); }
static void created(struct fx *f, double t, int pid, int tid)          { feed(f, MS_CREATED, t, 0, pid, tid, 0, 0); }
static void smsg(struct fx *f, double t, int cpu, int64_t rcvid, int spid) { feed(f, MS_SMSG, t, cpu, spid, 0, rcvid, 0); }
static void rmsg(struct fx *f, double t, int cpu, int64_t rcvid, int spid) { feed(f, MS_RMSG, t, cpu, spid, 0, rcvid, 0); }
static void reply(struct fx *f, double t, int cpu, int cpid, int ctid)  { feed(f, MS_REPLY, t, cpu, cpid, ctid, 0, 0); }
static void status(struct fx *f, double t, int cpu, int cpid, int ctid) { feed(f, MS_ERROR, t, cpu, cpid, ctid, 0, 0); }
static void gap(struct fx *f, double t, uint32_t dropped)               { feed(f, MS_GAP, t, 0, 0, 0, 0, dropped); }
static void proc_gone(struct fx *f, double t, int pid)                  { feed(f, MS_PROC_GONE, t, 0, pid, 0, 0, 0); }

static size_t open_count(struct fx *f) { return tracker_open(f->tr, NULL, 0); }

/* A client on cpu sends to a server that is waiting, and the server receives. Ends reply-blocked. */
static void send_and_receive(struct fx *f, double t, int cpu, int cpid, int spid, int64_t rcvid)
{
    running(f, t, cpu, cpid, 1);
    smsg(f, t + 1.0, cpu, rcvid, spid);
    blocked(f, t + 1.1, cpid, 1);
    running(f, t + 1.2, cpu, spid, 1);
    rmsg(f, t + 3.0, cpu, rcvid, spid);
}

/* ---------------------------------------------------------------- one call, start to end */

static void test_send_receive_reply(void)        /* trace t3a; claim NeverFullLine */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    other(&f, 3.1, S, 1);                         /* the server works */
    running(&f, 52.9, 1, S, 1);
    reply(&f, 53.0, 1, C, 1);
    ready(&f, 53.1, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].ctid, 1);
    CHECK_EQ(f.call[0].spid, S);
    CHECK_EQ(f.call[0].stid, 1);
    CHECK_EQ(f.call[0].t_send, MS(1.0));
    CHECK_EQ(f.call[0].t_recv, MS(3.0));
    CHECK_EQ(f.call[0].t_end, MS(53.0));
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(tracker_counts(f.tr)->calls, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_send_blocked_first(void)        /* the server is busy: THSEND, then THREPLY */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 1, C, 1);
    smsg(&f, 1.0, 1, 1, S);
    blocked(&f, 1.1, C, 1);                       /* send-blocked */
    running(&f, 20.9, 0, S, 1);
    rmsg(&f, 21.0, 0, 1, S);
    blocked(&f, 21.1, C, 1);                      /* now reply-blocked: the same call */
    reply(&f, 71.0, 0, C, 1);
    ready(&f, 71.1, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].t_send, MS(1.0));
    CHECK_EQ(f.call[0].t_recv, MS(21.0));
    CHECK_EQ(f.call[0].t_end, MS(71.0));
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    fx_done(&f);
}

static void test_status_reply(void)              /* MsgError: a status, not always a failure */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S2, 7);
    status(&f, 3.2, 0, C, 1);
    ready(&f, 3.3, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_STATUS);
    CHECK_EQ(f.call[0].spid, S2);
    CHECK_EQ(f.call[0].t_end, MS(3.2));
    fx_done(&f);
}

static void test_reply_without_start(void)       /* msgscope started mid-call; claim NeverPartial */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, S, 1);
    reply(&f, 1.0, 0, C, 1);
    ready(&f, 1.1, C, 1);

    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_blocked_now_is_shown(void)      /* claim NeverBlockedShown */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    running(&f, 0.0, 1, C, 1);
    smsg(&f, 1.0, 1, 1, S);
    blocked(&f, 1.1, C, 1);
    CHECK_EQ(tracker_open(f.tr, o, 4), 1);
    CHECK_EQ(o[0].cpid, C);
    CHECK_EQ(o[0].spid, S);
    CHECK_EQ(o[0].received, 0);
    CHECK_EQ(o[0].t_send, MS(1.0));

    running(&f, 1.2, 1, S, 3);
    rmsg(&f, 3.0, 1, 1, S);
    CHECK_EQ(tracker_open(f.tr, o, 4), 1);
    CHECK_EQ(o[0].received, 1);
    CHECK_EQ(o[0].stid, 3);
    CHECK_EQ(o[0].t_recv, MS(3.0));
    CHECK_EQ(f.n, 0);
    fx_done(&f);
}

static void test_two_clients_two_cpus(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    running(&f, 0.1, 1, C2, 4);
    smsg(&f, 1.0, 0, 1, S);                       /* C on cpu 0 sends to S */
    smsg(&f, 1.1, 1, 9, S2);                      /* C2 on cpu 1 sends to S2 */
    blocked(&f, 1.2, C, 1);
    blocked(&f, 1.3, C2, 4);
    running(&f, 1.4, 1, S2, 5);
    running(&f, 1.5, 0, S, 1);
    rmsg(&f, 2.0, 1, 9, S2);
    rmsg(&f, 2.5, 0, 1, S);
    reply(&f, 4.0, 1, C2, 4);
    reply(&f, 9.0, 0, C, 1);

    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[0].cpid, C2);
    CHECK_EQ(f.call[0].ctid, 4);
    CHECK_EQ(f.call[0].spid, S2);
    CHECK_EQ(f.call[0].stid, 5);
    CHECK_EQ(f.call[0].t_send, MS(1.1));
    CHECK_EQ(f.call[0].t_end, MS(4.0));
    CHECK_EQ(f.call[1].cpid, C);
    CHECK_EQ(f.call[1].spid, S);
    CHECK_EQ(f.call[1].t_send, MS(1.0));
    CHECK_EQ(f.call[1].t_recv, MS(2.5));
    CHECK_EQ(f.call[1].t_end, MS(9.0));
    fx_done(&f);
}

static void test_same_rcvid_two_servers(void)    /* rcvid is only unique inside one server */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 1, S);
    blocked(&f, 1.1, C, 1);
    running(&f, 1.2, 0, C2, 1);
    smsg(&f, 1.3, 0, 1, S2);                      /* the same rcvid, another server */
    blocked(&f, 1.4, C2, 1);
    running(&f, 1.5, 0, S2, 1);
    rmsg(&f, 2.0, 0, 1, S2);                      /* S2 receives: this is C2's call */

    CHECK_EQ(tracker_open(f.tr, o, 4), 2);
    for (int i = 0; i < 2; i++) {
        if (o[i].cpid == C)  CHECK_EQ(o[i].received, 0);
        if (o[i].cpid == C2) CHECK_EQ(o[i].received, 1);
    }
    fx_done(&f);
}

static void test_migrated_thread(void)           /* a thread that moved CPU is not left behind on the old one */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    running(&f, 0.5, 1, C, 1);                    /* now on cpu 1 */
    smsg(&f, 1.0, 0, 1, S);                       /* cpu 0: nobody is known to run there */
    CHECK_EQ(open_count(&f), 0);
    smsg(&f, 1.1, 1, 2, S2);                      /* cpu 1: this is C */
    CHECK_EQ(open_count(&f), 1);
    fx_done(&f);
}

/* Trace t3e, pid 3141657: the thread is preempted in the middle of its send, before it is blocked,
 * and goes on to finish the send on another CPU. Found by the cross-check with traceprinter. */
static void test_preempted_mid_send_and_moved_cpu(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.000, 0, 0x19, 1);                  /* SND_MESSAGE on cpu 0, to procnto */
    ready(&f, 1.050, C, 1);                       /* preempted: ready, not blocked yet */
    running(&f, 1.060, 0, C, 1);
    ready(&f, 1.110, C, 1);
    running(&f, 1.115, 1, C, 1);                  /* now on cpu 1 */
    CHECK_EQ(f.n, 0);                             /* none of that ended the call */
    blocked(&f, 1.117, C, 1);                     /* reply-blocked at last */
    CHECK_EQ(open_count(&f), 1);
    running(&f, 1.118, 1, 1, 15);
    rmsg(&f, 1.119, 1, 0x19, 1);
    reply(&f, 1.145, 1, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].spid, 1);
    CHECK_EQ(f.call[0].t_send, MS(1.000));
    CHECK_EQ(f.call[0].t_recv, MS(1.119));
    CHECK_EQ(f.call[0].t_end, MS(1.145));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

static void test_new_send_replaces_entry(void)   /* a send from a thread whose old call never ended */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 1, S);
    running(&f, 5.0, 0, C, 1);
    smsg(&f, 6.0, 0, 7, S2);
    blocked(&f, 6.1, C, 1);
    running(&f, 6.2, 0, S2, 1);
    rmsg(&f, 6.5, 0, 7, S2);
    reply(&f, 7.0, 0, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].spid, S2);
    CHECK_EQ(f.call[0].t_send, MS(6.0));
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_reply_from_another_process_is_not_shown(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S, 1);
    running(&f, 4.0, 1, OTHER, 1);
    reply(&f, 5.0, 1, C, 1);                      /* logged while a third process runs: cannot be S's reply */

    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_many_open_calls(void)
{
    struct fx f; fx_init(&f);
    for (int i = 0; i < 300; i++) {
        running(&f, i, 0, 5000 + i, 1 + i % 3);
        smsg(&f, i + 0.1, 0, i, S);
        blocked(&f, i + 0.2, 5000 + i, 1 + i % 3);
    }
    CHECK_EQ(open_count(&f), 300);
    running(&f, 400.0, 1, S, 1);
    for (int i = 0; i < 300; i++) {
        rmsg(&f, 400.0 + i, 1, i, S);
        reply(&f, 400.5 + i, 1, 5000 + i, 1 + i % 3);
    }
    CHECK_EQ(f.n, 300);
    CHECK_EQ(open_count(&f), 0);
    CHECK_EQ(tracker_counts(f.tr)->calls, 300);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(f.call[299].cpid, 5299);
    CHECK_EQ(f.call[299].t_send, MS(299.1));
    fx_done(&f);
}

/* ---------------------------------------------------------------- calls that end with no reply */

static void test_timeout_gives_unblocked(void)   /* trace t3c; claim NeverUnblockedShown */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 1, C2, 1);
    smsg(&f, 1.0, 1, 1, S);
    blocked(&f, 1.1, C2, 1);                      /* send-blocked: the server is busy */
    ready(&f, 101.0, C2, 1);                      /* the timeout. No reply, no error. */
    CHECK_EQ(f.n, 0);                             /* not decided yet */
    running(&f, 101.2, 1, C2, 1);
    CHECK_EQ(f.n, 0);
    smsg(&f, 101.5, 1, 7, S2);                    /* the client goes on: a new call (its printf) */

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].cpid, C2);
    CHECK_EQ(f.call[0].spid, S);
    CHECK_EQ(f.call[0].t_send, MS(1.0));
    CHECK_EQ(f.call[0].t_recv, 0);                /* never received */
    CHECK_EQ(f.call[0].t_end, MS(101.0));         /* the time of the ready event */

    blocked(&f, 101.6, C2, 1);
    running(&f, 101.7, 1, S2, 2);
    rmsg(&f, 101.8, 1, 7, S2);
    reply(&f, 102.0, 1, C2, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].result, MS_REPLIED);
    CHECK_EQ(f.call[1].spid, S2);
    CHECK_EQ(f.call[1].t_send, MS(101.5));
    fx_done(&f);
}

static void test_server_dies(void)               /* trace t3f */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    other(&f, 3.1, S, 1);
    running(&f, 1000.0, 0, S, 1);
    dead(&f, 1000.5, S, 1);                       /* kill -9 on the server */
    ready(&f, 1001.0, C, 1);                      /* the client is freed. No reply, no error. */
    running(&f, 1001.2, 0, C, 1);
    CHECK_EQ(f.n, 0);
    other(&f, 1001.5, C, 1);                      /* the client goes on to something else */

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].spid, S);
    CHECK_EQ(f.call[0].t_recv, MS(3.0));
    CHECK_EQ(f.call[0].t_end, MS(1001.0));
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_client_dies_while_blocked(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    dead(&f, 10.0, C, 1);                         /* dead, with no ready event */
    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 0);                  /* a dead thread is not "blocked now" */

    created(&f, 15.0, C, 1);                      /* a later thread with the same id starts clean */
    reply(&f, 20.0, 1, C, 1);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    fx_done(&f);
}

/* Seen in every recorded trace: a thread's last act is a message to the process manager.
 * The thread is marked dead, and only then is the reply logged. */
static void test_reply_after_dead_is_shown(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 20, 1);                      /* to procnto, pid 1 */
    dead(&f, 1.2, C, 1);
    CHECK_EQ(open_count(&f), 0);
    running(&f, 1.3, 0, 1, 15);
    rmsg(&f, 1.4, 0, 20, 1);
    reply(&f, 2.0, 0, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].spid, 1);
    CHECK_EQ(f.call[0].t_end, MS(2.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

/* Trace t3a, sh becoming demo_client: THDESTROY, THDEAD, the new program is loaded, and then a
 * REPLY_MESSAGE to the thread with no SND_MESSAGE before it. That reply is not a call. */
static void test_exec_reply_is_not_a_call(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    dead(&f, 1.0, C, 1);                          /* the old program's thread */
    running(&f, 1.1, 0, 1, 14);                   /* procnto loads the new program */
    reply(&f, 2.0, 0, C, 1);                      /* and starts the thread again */
    ready(&f, 2.1, C, 1);

    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);   /* not a call we failed to follow */
    CHECK_EQ(open_count(&f), 0);

    send_and_receive(&f, 3.0, 0, C, S, 1);        /* the new program's calls are tracked as normal */
    reply(&f, 8.0, 0, C, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    fx_done(&f);
}

/* Seen in every recorded trace: a driver thread dies and a new thread gets the same id, twice a
 * second. A new thread is logged as ready before it is logged as created. */
static void test_dead_thread_id_reused_shows_nothing(void)
{
    struct fx f; fx_init(&f);
    dead(&f, 1.0, C, 11);                         /* dead, no call open */
    ready(&f, 500.0, C, 11);                      /* a new thread with the same id */
    created(&f, 500.1, C, 11);
    running(&f, 500.2, 0, C, 11);
    other(&f, 500.5, C, 11);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);

    send_and_receive(&f, 600.0, 1, C2, S, 1);     /* dead with a call open, then the id is used again */
    dead(&f, 610.0, C2, 1);
    ready(&f, 700.0, C2, 1);
    other(&f, 700.5, C2, 1);
    CHECK_EQ(f.n, 0);                             /* the dead thread's call is not turned into "unblocked" */
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_dead_then_process_gone_shows_nothing(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    dead(&f, 10.0, C, 1);
    proc_gone(&f, 11.0, C);
    running(&f, 12.0, 1, S, 1);
    reply(&f, 13.0, 1, C, 1);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    fx_done(&f);
}

static void test_ready_then_dead_is_unblocked(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    ready(&f, 50.0, C, 1);
    dead(&f, 51.0, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].t_end, MS(50.0));
    fx_done(&f);
}

static void test_other_state_without_ready_drops_call(void)   /* events that make no sense: show nothing */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    other(&f, 10.0, C, 1);                        /* a blocked client cannot sleep without waking first */

    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    fx_done(&f);
}

static void test_proc_gone_removes_entries(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);
    CHECK_EQ(open_count(&f), 1);
    proc_gone(&f, 10.0, C);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_proc_gone_with_several_threads(void)
{
    struct fx f; fx_init(&f);
    for (int tid = 1; tid <= 3; tid++) {          /* three threads of one process, all blocked */
        running(&f, tid, 0, C, tid);
        smsg(&f, tid + 0.1, 0, tid, S);
        blocked(&f, tid + 0.2, C, tid);
    }
    send_and_receive(&f, 5.0, 1, C2, S2, 9);      /* and one call of another process */
    ready(&f, 8.0, C, 2);                         /* thread 2 woke up with no reply */
    CHECK_EQ(open_count(&f), 3);
    proc_gone(&f, 10.0, C);

    CHECK_EQ(f.n, 1);                             /* thread 2's call ended with no reply */
    CHECK_EQ(f.call[0].ctid, 2);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].t_end, MS(8.0));
    CHECK_EQ(open_count(&f), 1);                  /* only the other process's call is left */
    fx_done(&f);
}

/* ---------------------------------------------------------------- findings of the model check */

/* A call that ends with no reply must not stay "blocked" on screen. Rule NoStaleOpen. */
static void test_f1_no_reply_is_not_left_blocked(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 1, S);                       /* 1. the client sends; the tracker opens its entry */
    blocked(&f, 1.1, C, 1);
    CHECK_EQ(open_count(&f), 1);
    ready(&f, 101.0, C, 1);                       /* 2. the call times out: ready, and no reply */
    other(&f, 101.4, C, 1);                       /*    ...and the thread goes on */
                                                  /* 4. the stream is fully read */
    CHECK_EQ(open_count(&f), 0);                  /*    nothing is shown as blocked */
    CHECK_EQ(f.n, 1);                             /*    and the call is shown as unblocked */
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    fx_done(&f);
}

/* One lost event must never join two different calls into one line. Rule NoWrongLine. */
static void test_f2_lost_send_never_joins_two_calls(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 1, S);                       /* 1. first call: sent... */
    blocked(&f, 1.1, C, 1);
    ready(&f, 101.0, C, 1);                       /*    ...and it times out with no reply */
    running(&f, 101.2, 0, C, 1);
    gap(&f, 200.0, 1);                            /* 2. the second SND_MESSAGE is dropped; the kernel says so */
    running(&f, 200.1, 0, S, 1);
    rmsg(&f, 202.0, 0, 1, S);                     /* 4. REC_MESSAGE of the second call: the same server and rcvid */
    reply(&f, 252.0, 0, C, 1);                    /* 5. REPLY_MESSAGE of the second call */

    for (int i = 0; i < f.n; i++)                 /* 6. no line may start at 1 ms and end with this reply */
        CHECK(!(f.call[i].t_send == MS(1.0) && f.call[i].result != MS_UNBLOCKED));
    CHECK_EQ(f.n, 0);                             /* the gap cleared the first call: nothing is shown */
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);   /* and the stray reply is counted */
    CHECK_EQ(tracker_counts(f.tr)->lost, 1);
    fx_done(&f);
}

/* A timeout that does not end the call must not be shown as "unblocked". Rule UnblockedIsReal,
 * claim NeverLateReplyShown. Traces t3e and the --work-ms 300 run. */
static void test_f4_pulse_then_late_reply(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 1, C, S, 1);        /* 2. sent, received: the client is reply-blocked */
    other(&f, 3.1, S, 1);                         /*    the server works */
    CHECK_EQ(open_count(&f), 1);
    ready(&f, 101.0, C, 1);                       /* 3. the timeout: the client is ready... */
    CHECK_EQ(f.n, 0);                             /* 4. ...and that alone must not end the call */
    CHECK_EQ(open_count(&f), 0);                  /*    while its end is not known it is not shown as blocked */
    running(&f, 101.2, 0, C, 1);                  /*    it runs, the kernel pulses the server... */
    CHECK_EQ(f.n, 0);
    blocked(&f, 101.3, C, 1);                     /*    ...and it is reply-blocked again, with no new send */
    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 1);                  /* 5. the call is still open */
    running(&f, 300.9, 1, S, 1);
    reply(&f, 301.0, 1, C, 1);                    /*    the server replies 200 ms later */
    ready(&f, 301.1, C, 1);

    CHECK_EQ(f.n, 1);                             /* 6. one line: a reply, with the real times */
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].t_send, MS(1.0));
    CHECK_EQ(f.call[0].t_recv, MS(3.0));
    CHECK_EQ(f.call[0].t_end, MS(301.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_f4_pulse_then_status(void)      /* trace t3d: --no-reply, the server ends it with MsgError */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S, 1);
    other(&f, 3.1, S, 1);
    ready(&f, 101.0, C, 1);
    running(&f, 101.2, 0, C, 1);
    blocked(&f, 101.3, C, 1);
    running(&f, 101.4, 0, S, 1);
    status(&f, 101.5, 0, C, 1);
    ready(&f, 101.6, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_STATUS);
    CHECK_EQ(f.call[0].t_end, MS(101.5));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

/* ---------------------------------------------------------------- dropped events */

static void test_gap_clears_open_calls(void)
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S, 1);
    send_and_receive(&f, 5.0, 1, C2, S2, 9);
    CHECK_EQ(open_count(&f), 2);
    gap(&f, 10.0, 2484);

    CHECK_EQ(open_count(&f), 0);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->lost, 2484);
    CHECK_EQ(tracker_counts(f.tr)->gaps, 1);

    running(&f, 10.5, 0, S, 1);
    reply(&f, 11.0, 0, C, 1);                     /* replies to calls we no longer follow */
    running(&f, 11.5, 0, S2, 1);
    reply(&f, 12.0, 0, C2, 1);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 2);

    gap(&f, 13.0, 0);                             /* a jump in buffer numbers: no count given */
    CHECK_EQ(tracker_counts(f.tr)->gaps, 2);
    CHECK_EQ(tracker_counts(f.tr)->lost, 2484);
    fx_done(&f);
}

static void test_call_after_gap_is_shown(void)   /* claim NeverRecovers */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S, 1);
    gap(&f, 10.0, 13);
    send_and_receive(&f, 20.0, 0, C, S, 1);
    reply(&f, 25.0, 0, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].t_send, MS(21.0));
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    fx_done(&f);
}

static void test_gap_forgets_who_runs(void)      /* after a gap we no longer know which thread is on a CPU */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    gap(&f, 1.0, 5);
    smsg(&f, 2.0, 0, 1, S);                       /* maybe C, maybe not: do not guess */
    CHECK_EQ(open_count(&f), 0);
    running(&f, 3.0, 0, C, 1);                    /* now we know again */
    smsg(&f, 4.0, 0, 1, S);
    CHECK_EQ(open_count(&f), 1);
    fx_done(&f);
}

/* ================================================================ call types and real results
 *
 * The kernel can also log the entry and the exit of MsgSend (MS_KSEND and
 * MS_KEXIT). The order of events below is the one in the traces recorded
 * with those events on (tests/fixtures/t9*.kev):
 *
 *   client runs, KSEND, SMSG, client blocked, ..., RMSG, ..., REPLY,
 *   client ready, client runs, KEXIT
 *
 * Neither KSEND nor KEXIT names its thread: it is the one running on that CPU.
 * Tests named after a rule or a claim are from the model (docs/models/CallTypes.tla).
 */

enum { T_WRITE = 0x102, T_CONNECT = 0x100, SUB_OPEN = 2, T_DEMO = 0x200, ENOENT_ = 2, EBADF_ = 9, ETIMEDOUT_ = 260 };

static void ksend(struct fx *f, double t_ms, int cpu, unsigned mtype, unsigned msub)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = MS_KSEND; e.t_ns = MS(t_ms); e.cpu = cpu; e.mtype = mtype; e.msub = msub;
    tracker_feed(f->tr, &e);
}

static void kexit(struct fx *f, double t_ms, int cpu, int err, int64_t status)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = MS_KEXIT; e.t_ns = MS(t_ms); e.cpu = cpu; e.err = err; e.status = status;
    tracker_feed(f->tr, &e);
}

/* As send_and_receive, with the entry event first. Ends reply-blocked. */
static void typed_send_and_receive(struct fx *f, double t, int cpu, int cpid, int spid, int64_t rcvid, unsigned mtype, unsigned msub)
{
    running(f, t, cpu, cpid, 1);
    ksend(f, t + 0.9, cpu, mtype, msub);
    smsg(f, t + 1.0, cpu, rcvid, spid);
    blocked(f, t + 1.1, cpid, 1);
    running(f, t + 1.2, cpu, spid, 1);
    rmsg(f, t + 3.0, cpu, rcvid, spid);
}

/* The client wakes up after its reply, runs on cpu, and MsgSend returns there. */
static void wake_and_exit(struct fx *f, double t, int cpu, int cpid, int err, int64_t status)
{
    ready(f, t, cpid, 1);
    running(f, t + 0.1, cpu, cpid, 1);
    kexit(f, t + 0.2, cpu, err, status);
}

/* ---------------------------------------------------------------- the exit event ends the call */

static void test_exit_gives_ok(void)             /* trace t9a; claim NeverExactOk */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 1, C, S2, 7, T_WRITE, 0);
    reply(&f, 53.0, 1, C, 1);
    CHECK_EQ(f.n, 0);                             /* the reply is in, but the result is not known yet */
    wake_and_exit(&f, 53.1, 0, C, 0, 64);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].spid, S2);
    CHECK_EQ(f.call[0].stid, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, T_WRITE);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].err, 0);
    CHECK_EQ(f.call[0].status, 64);
    CHECK_EQ(f.call[0].t_send, MS(1.0));          /* the times do not change. The send event, not the entry... */
    CHECK_EQ(f.call[0].t_recv, MS(3.0));
    CHECK_EQ(f.call[0].t_end, MS(53.0));          /* ...and the reply, not the exit */
    CHECK_EQ(tracker_counts(f.tr)->calls, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_exit_gives_the_error_of_a_status_reply(void)   /* edge case: a resource manager answers with MsgError */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S2, 7, T_CONNECT, SUB_OPEN);
    status(&f, 3.2, 0, C, 1);
    CHECK_EQ(f.n, 0);
    wake_and_exit(&f, 3.3, 0, C, ENOENT_, 0);     /* open() of a path that is not there */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_STATUS);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].err, ENOENT_);
    CHECK_EQ(f.call[0].mtype, T_CONNECT);
    CHECK_EQ(f.call[0].msub, SUB_OPEN);
    CHECK_EQ(f.call[0].t_end, MS(3.2));

    typed_send_and_receive(&f, 10.0, 0, C, S2, 7, T_WRITE, 0);
    status(&f, 13.2, 0, C, 1);                    /* MsgError(EOK): a status reply that is not a failure */
    wake_and_exit(&f, 13.3, 0, C, 0, 0);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].result, MS_STATUS);
    CHECK_EQ(f.call[1].has_code, 1);
    CHECK_EQ(f.call[1].err, 0);
    fx_done(&f);
}

static void test_exit_error_with_no_reply_is_unblocked(void)    /* trace t9b; claim NeverExactError */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 1, C, 1);
    ksend(&f, 0.9, 1, T_DEMO, 0);
    smsg(&f, 1.0, 1, 1, S);
    blocked(&f, 1.1, C, 1);                       /* send-blocked: the server is busy */
    ready(&f, 101.0, C, 1);                       /* the timeout */
    running(&f, 101.1, 1, C, 1);
    CHECK_EQ(f.n, 0);
    kexit(&f, 101.2, 1, ETIMEDOUT_, 0);           /* MsgSend returns -1, ETIMEDOUT: that is the end of the call */

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].err, ETIMEDOUT_);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, T_DEMO);
    CHECK_EQ(f.call[0].t_recv, 0);                /* the server never received it */
    CHECK_EQ(f.call[0].t_end, MS(101.0));         /* when the thread woke up, as before */
    other(&f, 101.3, C, 1);                       /* the thread goes on: nothing more comes of it */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);

    /* the same, but the wake-up was not seen: the call ends at the exit */
    running(&f, 200.0, 1, C, 1);
    ksend(&f, 200.9, 1, T_DEMO, 0);
    smsg(&f, 201.0, 1, 1, S);
    kexit(&f, 301.2, 1, ETIMEDOUT_, 0);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[1].t_end, MS(301.2));
    fx_done(&f);
}

static void test_exit_after_pulse_and_late_reply(void)          /* trace t9c; claim NeverLateReplyExact */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 1, C, S, 1, T_DEMO, 0);
    other(&f, 3.1, S, 1);
    ready(&f, 101.0, C, 1);                       /* the timeout: ready, runs, pulses the server... */
    running(&f, 101.2, 0, C, 1);
    blocked(&f, 101.3, C, 1);                     /* ...and blocks again. MsgSend has NOT returned: no exit event. */
    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 1);
    running(&f, 300.9, 1, S, 1);
    reply(&f, 301.0, 1, C, 1);
    CHECK_EQ(f.n, 0);
    wake_and_exit(&f, 301.1, 0, C, 0, 0);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].err, 0);                   /* the client printed "reply after 300.6 ms": it worked */
    CHECK_EQ(f.call[0].t_end, MS(301.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

/* Step for step: a shell spawns a child. Rule UnblockedIsReal.
 * Seen five times in one trace (a shell pipeline); trace t9d holds it. */
static void test_f1_wake_inside_the_call_does_not_end_it(void)
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, 1, 32, 0x010, 6);     /* 2. _PROC_SPAWN to the process manager; reply-blocked */
    ready(&f, 1.5, C, 1);                         /* 3. while the child is made, the kernel logs: ready... */
    running(&f, 1.6, 1, C, 1);                    /*    ...runs... */
    other(&f, 1.7, C, 1);                         /*    ...waits on a mutex. MsgSend has NOT returned. */
    CHECK_EQ(f.n, 0);                             /* 4. this must not be read as "the call ended with no reply" */
    running(&f, 2.9, 0, 1, 16);
    status(&f, 3.0, 0, C, 1);                     /* 5. the process manager answers with MsgError */
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);   /*    and that reply belongs to a call we still follow */
    wake_and_exit(&f, 3.1, 0, C, 0, 12);          /* 6. MsgSend returns 12, with no error */

    CHECK_EQ(f.n, 1);                             /* one line, with the real end and the real result */
    CHECK_EQ(f.call[0].result, MS_STATUS);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].err, 0);
    CHECK_EQ(f.call[0].status, 12);
    CHECK_EQ(f.call[0].mtype, 0x010);
    CHECK_EQ(f.call[0].t_end, MS(3.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(open_count(&f), 0);

    /* Had MsgSend failed after such a wake-up, the call ended at the LAST time the thread woke. */
    typed_send_and_receive(&f, 10.0, 0, C, S, 1, T_DEMO, 0);
    ready(&f, 20.0, C, 1);
    running(&f, 20.1, 1, C, 1);
    other(&f, 20.2, C, 1);
    ready(&f, 30.0, C, 1);
    running(&f, 30.1, 1, C, 1);
    kexit(&f, 30.2, 1, ETIMEDOUT_, 0);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[1].err, ETIMEDOUT_);
    CHECK_EQ(f.call[1].t_end, MS(30.0));
    fx_done(&f);
}

static void test_exit_ok_with_no_reply_is_dropped(void)         /* edge case: an exit says "worked", no reply was seen */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    running(&f, 50.0, 0, C, 1);                   /* the reply and the wake-up are missing from the stream */
    kexit(&f, 50.1, 0, 0, 64);

    CHECK_EQ(f.n, 0);                             /* never guess the end of a call */
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    CHECK_EQ(tracker_counts(f.tr)->bad_order, 1);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_send_that_never_sent_is_not_a_call(void)       /* rule NeverSentNeverShown, claim NeverEarlySkipped */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    ksend(&f, 1.0, 0, T_WRITE, 0);                /* MsgSend on a bad connection id... */
    kexit(&f, 1.1, 0, EBADF_, 0);                 /* ...returns at once. No SND_MESSAGE: no server ever saw it. */

    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->never_sent, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(tracker_counts(f.tr)->calls, 0);
    CHECK_EQ(open_count(&f), 0);

    typed_send_and_receive(&f, 10.0, 0, C, S, 1, T_DEMO, 0);    /* the thread's next call is a call like any other */
    reply(&f, 14.0, 0, C, 1);
    wake_and_exit(&f, 14.1, 0, C, 0, 0);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].mtype, T_DEMO);            /* with its own type, not the failed one's */
    CHECK_EQ(f.call[0].err, 0);
    fx_done(&f);
}

static void test_exit_with_nothing_open_is_ignored(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    kexit(&f, 1.0, 0, 0, 0);                      /* a call that began before the events were on */
    kexit(&f, 2.0, 0, ENOENT_, 0);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    CHECK_EQ(tracker_counts(f.tr)->never_sent, 0);
    fx_done(&f);
}

static void test_exit_on_a_cpu_with_no_known_thread(void)       /* edge case */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    reply(&f, 5.0, 0, C, 1);
    ready(&f, 5.1, C, 1);
    kexit(&f, 5.3, 5, 0, 64);                     /* on CPU 5, where we never saw a thread run: whose is it? */
    CHECK_EQ(f.n, 0);                             /* not given to anyone */
    other(&f, 6.0, C, 1);                         /* the client goes on: its call is shown without a result code */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_type, 1);
    fx_done(&f);
}

static void test_no_entry_event_is_shown_at_the_reply(void)     /* types off, an old file, or a call that began early */
{
    struct fx f; fx_init(&f);
    send_and_receive(&f, 0.0, 0, C, S, 1);        /* no KSEND before the SMSG */
    reply(&f, 5.0, 0, C, 1);
    CHECK_EQ(f.n, 1);                             /* at the reply, as msgscope did before */
    CHECK_EQ(f.call[0].has_type, 0);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    wake_and_exit(&f, 5.1, 0, C, 0, 0);           /* the events came on meanwhile: this exit fits nothing */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);

    /* A call with no entry event that ends with no reply. If its exit is seen, it still says how. */
    running(&f, 10.0, 0, C, 1);
    smsg(&f, 11.0, 0, 1, S);
    blocked(&f, 11.1, C, 1);
    ready(&f, 111.0, C, 1);
    running(&f, 111.1, 0, C, 1);
    kexit(&f, 111.2, 0, ETIMEDOUT_, 0);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[1].has_type, 0);
    CHECK_EQ(f.call[1].has_code, 1);
    CHECK_EQ(f.call[1].err, ETIMEDOUT_);
    CHECK_EQ(f.call[1].t_end, MS(111.0));
    fx_done(&f);
}

static void test_two_clients_exits_do_not_mix(void)             /* rule CodeIsRight; edge case: two replies at the same time */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    typed_send_and_receive(&f, 0.5, 1, C2, S2, 9, T_CONNECT, SUB_OPEN);
    status(&f, 10.0, 1, C2, 1);                   /* C2 is answered first... */
    running(&f, 10.05, 0, S, 1);
    reply(&f, 10.1, 0, C, 1);
    CHECK_EQ(f.n, 0);
    ready(&f, 10.2, C, 1);
    ready(&f, 10.2, C2, 1);
    running(&f, 10.3, 0, C, 1);                   /* ...but C runs first */
    kexit(&f, 10.4, 0, 0, 64);
    CHECK_EQ(f.n, 1);
    running(&f, 12.0, 1, C2, 1);                  /* C2 is slow to run again */
    kexit(&f, 12.1, 1, ENOENT_, 0);

    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[0].cpid, C);                  /* each exit went to the thread running on its CPU */
    CHECK_EQ(f.call[0].err, 0);
    CHECK_EQ(f.call[0].status, 64);
    CHECK_EQ(f.call[0].mtype, T_WRITE);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[1].cpid, C2);
    CHECK_EQ(f.call[1].err, ENOENT_);
    CHECK_EQ(f.call[1].mtype, T_CONNECT);
    CHECK_EQ(f.call[1].result, MS_STATUS);
    CHECK_EQ(f.call[0].t_end, MS(10.1));          /* edge case: lines come out at the exit, so these two swapped places; */
    CHECK_EQ(f.call[1].t_end, MS(10.0));          /* their times are still the times of their replies */
    fx_done(&f);
}

static void test_one_line_per_call(void)         /* rule OneLinePerCall */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    reply(&f, 5.0, 0, C, 1);
    wake_and_exit(&f, 5.1, 0, C, 0, 64);
    CHECK_EQ(f.n, 1);
    kexit(&f, 5.4, 0, 0, 64);                     /* everything that can hand a call out, once more */
    other(&f, 5.5, C, 1);
    dead(&f, 5.6, C, 1);
    proc_gone(&f, 5.7, C);
    gap(&f, 5.8, 3);
    tracker_flush(f.tr);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(tracker_counts(f.tr)->calls, 1);
    fx_done(&f);
}

static void test_exit_code_after_gap(void)       /* claim NeverExactAfterGap */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    gap(&f, 10.0, 13);
    CHECK_EQ(open_count(&f), 0);
    kexit(&f, 10.5, 0, 0, 64);                    /* the exit of the call the gap cleared: whose it is, is no longer known */
    CHECK_EQ(f.n, 0);
    typed_send_and_receive(&f, 20.0, 0, C, S, 1, T_DEMO, 0);
    reply(&f, 25.0, 0, C, 1);
    wake_and_exit(&f, 25.1, 0, C, 0, 0);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].t_send, MS(21.0));
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].mtype, T_DEMO);
    fx_done(&f);
}

/* ---------------------------------------------------------------- the entry event opens the call */

static void test_entry_then_send_keeps_the_type(void)
{
    struct fx f; fx_init(&f);
    struct ms_open o[2];
    running(&f, 0.0, 1, C, 1);
    ksend(&f, 0.9, 1, T_CONNECT, SUB_OPEN);
    smsg(&f, 1.0, 1, 4, S2);
    blocked(&f, 1.1, C, 1);
    CHECK_EQ(tracker_open(f.tr, o, 2), 1);
    CHECK_EQ(o[0].cpid, C);
    CHECK_EQ(o[0].spid, S2);
    CHECK_EQ(o[0].t_send, MS(1.0));               /* the call starts at the send event, as before */
    running(&f, 1.2, 1, S2, 3);
    rmsg(&f, 2.0, 1, 4, S2);
    reply(&f, 2.5, 1, C, 1);
    wake_and_exit(&f, 2.6, 1, C, 0, 0);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, T_CONNECT);
    CHECK_EQ(f.call[0].msub, SUB_OPEN);
    CHECK_EQ(f.call[0].stid, 3);
    fx_done(&f);
}

static void test_entry_on_one_cpu_send_after_a_move(void)       /* edge case: preempted between the entry and the send */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    ksend(&f, 0.5, 0, T_WRITE, 0);                /* enters MsgSend on CPU 0... */
    ready(&f, 0.6, C, 1);                         /* ...is preempted before the message is sent... */
    running(&f, 0.6, 0, OTHER, 1);
    running(&f, 0.8, 1, C, 1);                    /* ...and goes on, on CPU 1 */
    smsg(&f, 1.0, 1, 1, S);
    blocked(&f, 1.1, C, 1);
    CHECK_EQ(f.n, 0);
    CHECK_EQ(open_count(&f), 1);
    running(&f, 1.2, 0, S, 1);
    rmsg(&f, 3.0, 0, 1, S);
    reply(&f, 5.0, 0, C, 1);
    wake_and_exit(&f, 5.1, 1, C, 0, 64);

    CHECK_EQ(f.n, 1);                             /* the entry is kept per thread, not per CPU */
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, T_WRITE);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

/* Found in trace t9d by the cross-check with traceprinter: a thread enters MsgSend, waits on a
 * mutex before its message is sent, and another thread enters a send on the same CPU meanwhile. */
static void test_entry_then_mutex_then_send_keeps_its_own_type(void)
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 1, C, 1);
    ksend(&f, 0.5, 1, 0x040, 0);                  /* C enters MsgSend with a _MEM_MAP message... */
    other(&f, 0.6, C, 1);                         /* ...and waits on a mutex: nothing is sent yet */
    ready(&f, 0.7, C, 1);
    running(&f, 0.7, 1, C2, 1);                   /* C2 gets the CPU */
    ksend(&f, 0.8, 1, T_CONNECT, SUB_OPEN);       /* and enters a send of its own */
    ready(&f, 0.85, C2, 1);
    running(&f, 0.9, 1, C, 1);                    /* C runs again, on the same CPU */
    smsg(&f, 1.0, 1, 24, 1);                      /* this send is C's: the type is the one C entered with */
    blocked(&f, 1.1, C, 1);
    running(&f, 1.2, 1, 1, 16);
    rmsg(&f, 1.5, 1, 24, 1);
    reply(&f, 2.0, 1, C, 1);
    wake_and_exit(&f, 2.1, 0, C, 0, 0);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, 0x040);             /* not C2's 0x100 */
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].t_send, MS(1.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

static void test_new_entry_hands_out_an_answered_call(void)     /* claim NeverFallbackShown */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    reply(&f, 5.0, 0, C, 1);
    ready(&f, 5.1, C, 1);
    running(&f, 5.2, 0, C, 1);                    /* the exit event is missing */
    CHECK_EQ(f.n, 0);
    ksend(&f, 9.9, 0, T_DEMO, 0);                 /* the thread's next call begins */
    CHECK_EQ(f.n, 1);                             /* the old one is complete but for its result code: shown without it */
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, T_WRITE);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].t_end, MS(5.0));

    smsg(&f, 10.0, 0, 1, S);                      /* and the new call is its own call */
    blocked(&f, 10.1, C, 1);
    running(&f, 10.2, 0, S, 1);
    rmsg(&f, 11.0, 0, 1, S);
    reply(&f, 12.0, 0, C, 1);
    wake_and_exit(&f, 12.1, 0, C, 0, 0);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].mtype, T_DEMO);
    CHECK_EQ(f.call[1].has_code, 1);
    CHECK_EQ(f.call[1].t_send, MS(10.0));
    fx_done(&f);
}

static void test_new_entry_after_wakeup_gives_unblocked(void)   /* claim NeverFallbackUnblock */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    smsg(&f, 1.0, 0, 1, S);                       /* a call with no entry event */
    blocked(&f, 1.1, C, 1);
    ready(&f, 101.0, C, 1);                       /* it times out; the exit event is not there either */
    running(&f, 101.1, 0, C, 1);
    ksend(&f, 150.0, 0, T_DEMO, 0);               /* the next call's entry: the old call ended with no reply */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);
    CHECK_EQ(f.call[0].t_end, MS(101.0));
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].has_type, 0);
    fx_done(&f);
}

static void test_calling_is_not_blocked_now(void)               /* rule NoStaleOpen */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, C, 1);
    ksend(&f, 0.5, 0, T_WRITE, 0);
    CHECK_EQ(open_count(&f), 0);                  /* inside MsgSend, but nothing is sent yet: not blocked */
    ready(&f, 0.6, C, 1);                         /* preempted: this is not "woke up with no reply" */
    running(&f, 0.7, 0, C, 1);
    CHECK_EQ(f.n, 0);
    smsg(&f, 1.0, 0, 1, S);
    blocked(&f, 1.1, C, 1);
    CHECK_EQ(open_count(&f), 1);                  /* now it is */
    CHECK_EQ(f.n, 0);
    fx_done(&f);
}

/* ---------------------------------------------------------------- when the exit event never comes */

static void test_answered_is_not_blocked_now(void)              /* rule NoStaleOpen */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    CHECK_EQ(open_count(&f), 1);
    reply(&f, 5.0, 0, C, 1);
    CHECK_EQ(open_count(&f), 0);                  /* it has its reply: not blocked, though not handed out yet */
    CHECK_EQ(f.n, 0);
    ready(&f, 5.1, C, 1);                         /* waking up after the reply is not "woke up with no reply" */
    CHECK_EQ(f.n, 0);
    blocked(&f, 5.15, C, 1);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_answered_then_other_state(void)
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    status(&f, 5.0, 0, C, 1);
    ready(&f, 5.1, C, 1);
    running(&f, 5.2, 0, C, 1);
    other(&f, 5.5, C, 1);                         /* the thread went on to something else: no exit event will come */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_STATUS);        /* shown the way msgscope showed it before */
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].t_end, MS(5.0));
    CHECK_EQ(tracker_counts(f.tr)->partial, 0);
    fx_done(&f);
}

static void test_answered_then_thread_dies(void)                /* edge case */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    reply(&f, 5.0, 0, C, 1);
    dead(&f, 5.1, C, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(open_count(&f), 0);
    fx_done(&f);
}

static void test_answered_then_process_exits(void)
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    typed_send_and_receive(&f, 0.5, 1, C2, S2, 9, T_DEMO, 0);
    reply(&f, 5.0, 0, C, 1);
    proc_gone(&f, 5.1, C);
    CHECK_EQ(f.n, 1);                             /* C's answered call is shown; C2's open call is not touched */
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(open_count(&f), 1);
    fx_done(&f);
}

static void test_answered_then_gap(void)                        /* edge case: events dropped while a call is answered */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    typed_send_and_receive(&f, 0.5, 1, C2, S2, 9, T_DEMO, 0);
    reply(&f, 5.0, 0, C, 1);
    gap(&f, 6.0, 40);
    CHECK_EQ(f.n, 1);                             /* C's call had its reply: complete, so it is shown */
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(open_count(&f), 0);                  /* C2's call was open: cleared, as before */
    CHECK_EQ(tracker_counts(f.tr)->lost, 40);
    fx_done(&f);
}

static void test_flush_hands_out_answered_calls(void)           /* edge case: the stream ends */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, S, 1, T_WRITE, 0);
    typed_send_and_receive(&f, 0.5, 1, C2, S2, 9, T_DEMO, 0);
    reply(&f, 5.0, 0, C, 1);
    CHECK_EQ(f.n, 0);
    tracker_flush(f.tr);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, C);
    CHECK_EQ(f.call[0].has_code, 0);
    CHECK_EQ(f.call[0].has_type, 1);
    tracker_flush(f.tr);                          /* twice is fine */
    CHECK_EQ(f.n, 1);
    fx_done(&f);
}

static void test_reply_to_a_dead_thread_is_shown_at_once(void)  /* edge case: a dead thread logs no exit */
{
    struct fx f; fx_init(&f);
    typed_send_and_receive(&f, 0.0, 0, C, 1, 3, 0x010, 0);       /* the thread's last message, to the process manager */
    dead(&f, 4.0, C, 1);
    CHECK_EQ(f.n, 0);
    running(&f, 4.5, 0, 1, 1);
    reply(&f, 5.0, 0, C, 1);
    CHECK_EQ(f.n, 1);                             /* not held back for an exit event that cannot come */
    CHECK_EQ(f.call[0].result, MS_REPLIED);
    CHECK_EQ(f.call[0].has_type, 1);
    CHECK_EQ(f.call[0].mtype, 0x010);
    CHECK_EQ(f.call[0].has_code, 0);
    fx_done(&f);
}

/* ---------------------------------------------------------------- process names */

static void test_names(void)
{
    struct names *n = names_new();
    CHECK(names_get(n, S) == NULL);
    names_set(n, S, "./demo_server");
    names_set(n, 1, "/proc/boot/procnto-smp-instr");
    names_set(n, S2, "pipe");
    CHECK_STR(names_get(n, S), "demo_server");
    CHECK_STR(names_get(n, 1), "procnto-smp-instr");
    CHECK_STR(names_get(n, S2), "pipe");

    names_set(n, S, "/data/home/root/other_name");          /* the same pid again: the new name wins */
    CHECK_STR(names_get(n, S), "other_name");

    for (int pid = 10000; pid < 11000; pid++) {              /* many pids */
        char path[32];
        snprintf(path, sizeof(path), "/bin/p%d", pid);
        names_set(n, pid, path);
    }
    CHECK_STR(names_get(n, 10000), "p10000");
    CHECK_STR(names_get(n, 10999), "p10999");
    CHECK_STR(names_get(n, S2), "pipe");

    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = MS_PROC_NAME; e.pid = C; e.name = "./demo_client";
    names_feed(n, &e);
    CHECK_STR(names_get(n, C), "demo_client");
    e.type = MS_PROC_GONE; e.name = NULL;
    names_feed(n, &e);
    CHECK(names_get(n, C) == NULL);

    /* A new process goes by its parent's name until it runs a program of its own. */
    names_set(n, 500, "/proc/boot/ksh");
    e.type = MS_PROC_NEW; e.pid = 501; e.tid = 500;          /* tid holds the parent */
    names_feed(n, &e);
    CHECK_STR(names_get(n, 501), "ksh");
    e.type = MS_PROC_NAME; e.pid = 501; e.name = "./demo_client";   /* the child runs another program */
    names_feed(n, &e);
    CHECK_STR(names_get(n, 501), "demo_client");
    e.type = MS_PROC_NEW; e.pid = 502; e.tid = 9999; e.name = NULL; /* a parent we have no name for */
    names_feed(n, &e);
    CHECK(names_get(n, 502) == NULL);
    names_free(n);
}

static void test_pid_reuse(void)
{
    struct names *n = names_new();                           /* the name is forgotten when the process exits */
    names_set(n, C, "./demo_client");
    names_forget(n, C);
    CHECK(names_get(n, C) == NULL);
    names_set(n, C, "/proc/boot/ksh");
    CHECK_STR(names_get(n, C), "ksh");
    names_free(n);

    struct fx f; fx_init(&f);                                /* and so are the calls of its threads */
    send_and_receive(&f, 0.0, 0, C, S, 1);
    proc_gone(&f, 10.0, C);
    running(&f, 20.0, 0, S, 1);
    reply(&f, 21.0, 0, C, 1);                                /* to a thread of the new process with that pid */
    CHECK_EQ(f.n, 0);
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    fx_done(&f);
}

int main(void)
{
    RUN(test_send_receive_reply);
    RUN(test_send_blocked_first);
    RUN(test_status_reply);
    RUN(test_reply_without_start);
    RUN(test_blocked_now_is_shown);
    RUN(test_two_clients_two_cpus);
    RUN(test_same_rcvid_two_servers);
    RUN(test_migrated_thread);
    RUN(test_preempted_mid_send_and_moved_cpu);
    RUN(test_new_send_replaces_entry);
    RUN(test_reply_from_another_process_is_not_shown);
    RUN(test_many_open_calls);
    RUN(test_timeout_gives_unblocked);
    RUN(test_server_dies);
    RUN(test_client_dies_while_blocked);
    RUN(test_reply_after_dead_is_shown);
    RUN(test_exec_reply_is_not_a_call);
    RUN(test_dead_thread_id_reused_shows_nothing);
    RUN(test_dead_then_process_gone_shows_nothing);
    RUN(test_ready_then_dead_is_unblocked);
    RUN(test_other_state_without_ready_drops_call);
    RUN(test_proc_gone_removes_entries);
    RUN(test_proc_gone_with_several_threads);
    RUN(test_f1_no_reply_is_not_left_blocked);
    RUN(test_f2_lost_send_never_joins_two_calls);
    RUN(test_f4_pulse_then_late_reply);
    RUN(test_f4_pulse_then_status);
    RUN(test_gap_clears_open_calls);
    RUN(test_call_after_gap_is_shown);
    RUN(test_gap_forgets_who_runs);
    RUN(test_exit_gives_ok);
    RUN(test_exit_gives_the_error_of_a_status_reply);
    RUN(test_exit_error_with_no_reply_is_unblocked);
    RUN(test_exit_after_pulse_and_late_reply);
    RUN(test_f1_wake_inside_the_call_does_not_end_it);
    RUN(test_exit_ok_with_no_reply_is_dropped);
    RUN(test_send_that_never_sent_is_not_a_call);
    RUN(test_exit_with_nothing_open_is_ignored);
    RUN(test_exit_on_a_cpu_with_no_known_thread);
    RUN(test_no_entry_event_is_shown_at_the_reply);
    RUN(test_two_clients_exits_do_not_mix);
    RUN(test_one_line_per_call);
    RUN(test_exit_code_after_gap);
    RUN(test_entry_then_send_keeps_the_type);
    RUN(test_entry_on_one_cpu_send_after_a_move);
    RUN(test_entry_then_mutex_then_send_keeps_its_own_type);
    RUN(test_new_entry_hands_out_an_answered_call);
    RUN(test_new_entry_after_wakeup_gives_unblocked);
    RUN(test_calling_is_not_blocked_now);
    RUN(test_answered_is_not_blocked_now);
    RUN(test_answered_then_other_state);
    RUN(test_answered_then_thread_dies);
    RUN(test_answered_then_process_exits);
    RUN(test_answered_then_gap);
    RUN(test_flush_hands_out_answered_calls);
    RUN(test_reply_to_a_dead_thread_is_shown_at_once);
    RUN(test_names);
    RUN(test_pid_reuse);
    return T_DONE("test_tracker");
}
