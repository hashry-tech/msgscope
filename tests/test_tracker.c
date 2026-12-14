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

/* ---------------------------------------------------------------- calls made inside calls
 *
 * A server thread that holds a client's message
 * (received, not answered) and sends a message of its own makes a call
 * "inside" the client's call. The model is docs/models/Chains.tla.
 */

/* Thread cpid/ctid, on cpu, sends to spid. Thread stid of spid receives. Ends reply-blocked. */
static void hop(struct fx *f, double t, int cpu, int cpid, int ctid, int spid, int stid, int64_t rcvid)
{
    running(f, t, cpu, cpid, ctid);
    smsg(f, t + 0.1, cpu, rcvid, spid);
    blocked(f, t + 0.2, cpid, ctid);
    running(f, t + 0.3, cpu, spid, stid);
    rmsg(f, t + 0.4, cpu, rcvid, spid);
}

/* Thread stid of spid, on cpu, answers the call of cpid/ctid. */
static void answer(struct fx *f, double t, int cpu, int spid, int stid, int cpid, int ctid)
{
    running(f, t, cpu, spid, stid);
    reply(f, t + 0.1, cpu, cpid, ctid);
    ready(f, t + 0.2, cpid, ctid);
}

/* The open call of this client thread, or NULL. */
static const struct ms_open *open_of(struct fx *f, struct ms_open *o, size_t max, int cpid, int ctid)
{
    size_t n = tracker_open(f->tr, o, max);
    for (size_t i = 0; i < n && i < max; i++)
        if (o[i].cpid == cpid && o[i].ctid == ctid) return &o[i];
    return NULL;
}

static void test_call_has_an_id(void)
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    answer(&f, 10.0, 0, S, 1, C, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].id, 1);
    CHECK_EQ(f.call[0].parent_id, 0);             /* made inside no other call */
    CHECK_EQ(f.call[0].root_id, 1);               /* so it is its own top call */
    CHECK_EQ(f.call[0].depth, 0);
    CHECK_EQ(f.call[0].guess, 0);
    CHECK_EQ(f.call[0].handed, 0);
    CHECK_EQ(f.call[0].root_open, 0);
    fx_done(&f);
}

static void test_ids_count_up_in_start_order(void)     /* by when a call began, not by when it ended */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    hop(&f, 1.0, 1, C2, 1, S2, 1, 2);
    answer(&f, 10.0, 1, S2, 1, C2, 1);            /* the second call ends first */
    answer(&f, 11.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[0].cpid, C2);
    CHECK_EQ(f.call[0].id, 2);
    CHECK_EQ(f.call[1].cpid, C);
    CHECK_EQ(f.call[1].id, 1);

    gap(&f, 20.0, 5);                             /* dropped events do not send the counter back */
    hop(&f, 30.0, 0, C, 1, S, 1, 3);
    answer(&f, 40.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[2].id, 3);
    fx_done(&f);
}

static void test_id_is_kept_from_entry_to_send(void)   /* a call begins at the entry of MsgSend when the kernel logs it */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    typed_send_and_receive(&f, 0.0, 1, C, S, 7, T_WRITE, 0);
    const struct ms_open *mine = open_of(&f, o, 4, C, 1);
    CHECK(mine != NULL);
    if (mine != NULL) CHECK_EQ(mine->id, 1);       /* the entry and the send are one call: one id */
    reply(&f, 53.0, 1, C, 1);
    wake_and_exit(&f, 53.1, 0, C, 0, 64);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].id, 1);

    running(&f, 60.0, 0, C2, 1);
    ksend(&f, 60.1, 0, T_WRITE, 0);               /* entered MsgSend on a bad connection id... */
    kexit(&f, 60.2, 0, EBADF_, 0);                /* ...and left with nothing sent: not a call, but number 2 is used up */
    CHECK_EQ(f.n, 1);

    hop(&f, 70.0, 0, C, 1, S, 1, 8);
    answer(&f, 80.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].id, 3);
    fx_done(&f);
}

static void test_link_one_held(void)              /* claim NeverSureRight */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* the client's call: id 1. S/1 holds its message */
    hop(&f, 5.0, 0, S, 1, S2, 1, 2);              /* S/1 sends before it answers: id 2, inside call 1 */
    answer(&f, 55.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, S);
    CHECK_EQ(f.call[0].id, 2);
    CHECK_EQ(f.call[0].parent_id, 1);
    CHECK_EQ(f.call[0].root_id, 1);
    CHECK_EQ(f.call[0].depth, 1);
    CHECK_EQ(f.call[0].guess, 0);                 /* S/1 held exactly one message */
    answer(&f, 60.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].id, 1);
    CHECK_EQ(f.call[1].parent_id, 0);
    CHECK_EQ(f.call[1].handed, 0);                /* the thread that received also answered */

    /* The next client. S/1 holds one message again, and its new call belongs to that one. */
    hop(&f, 70.0, 0, C2, 1, S, 1, 3);             /* id 3 */
    hop(&f, 75.0, 0, S, 1, S2, 1, 4);             /* id 4 */
    answer(&f, 80.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[2].id, 4);
    CHECK_EQ(f.call[2].parent_id, 3);
    CHECK_EQ(f.call[2].root_id, 3);
    CHECK_EQ(f.call[2].guess, 0);
    fx_done(&f);
}

static void test_link_none_held(void)             /* edge cases: no message held, and another thread than the receiver */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, S, 1, S2, 1, 1);              /* a server thread that holds nothing sends */
    answer(&f, 5.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].parent_id, 0);
    CHECK_EQ(f.call[0].root_id, f.call[0].id);
    CHECK_EQ(f.call[0].depth, 0);

    hop(&f, 10.0, 0, C, 1, S, 1, 2);              /* S/1 holds the client's message: id 2 */
    hop(&f, 15.0, 1, S, 2, S2, 1, 3);             /* S/2 sends. It holds nothing: a top call. A missing link at worst, never a wrong one. */
    answer(&f, 20.0, 1, S2, 1, S, 2);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].cpid, S);
    CHECK_EQ(f.call[1].ctid, 2);
    CHECK_EQ(f.call[1].parent_id, 0);
    CHECK_EQ(f.call[1].root_id, 3);
    fx_done(&f);
}

static void test_link_three_deep(void)            /* claim NeverTreeOfThree */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1: client > S */
    hop(&f, 5.0, 0, S, 1, S2, 1, 2);              /* id 2: S > S2, inside 1 */
    hop(&f, 9.0, 0, S2, 1, OTHER, 1, 3);          /* id 3: S2 > OTHER, inside 2 */
    answer(&f, 20.0, 0, OTHER, 1, S2, 1);
    answer(&f, 30.0, 0, S2, 1, S, 1);
    answer(&f, 40.0, 0, S, 1, C, 1);

    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[0].id, 3);
    CHECK_EQ(f.call[0].parent_id, 2);
    CHECK_EQ(f.call[0].root_id, 1);
    CHECK_EQ(f.call[0].depth, 2);
    CHECK_EQ(f.call[0].root_open, 1);
    CHECK_EQ(f.call[1].id, 2);
    CHECK_EQ(f.call[1].parent_id, 1);
    CHECK_EQ(f.call[1].root_id, 1);
    CHECK_EQ(f.call[1].depth, 1);
    CHECK_EQ(f.call[1].root_open, 1);
    CHECK_EQ(f.call[2].id, 1);
    CHECK_EQ(f.call[2].parent_id, 0);
    CHECK_EQ(f.call[2].root_id, 1);
    CHECK_EQ(f.call[2].depth, 0);
    CHECK_EQ(f.call[2].root_open, 0);
    for (int i = 0; i < 3; i++) CHECK_EQ(f.call[i].guess, 0);
    fx_done(&f);
}

static void test_link_depth_is_cut_at_16(void)    /* a chain deeper than 16 starts again as a top call */
{
    struct fx f; fx_init(&f);
    struct ms_open o[32];
    enum { BASE = 5000 };
    for (int i = 0; i < 18; i++)                  /* process BASE+i sends to BASE+i+1, which then sends on: ids 1 to 18 */
        hop(&f, i * 1.0, 0, BASE + i, 1, BASE + i + 1, 1, 100 + i);

    const struct ms_open *deep = open_of(&f, o, 32, BASE + 16, 1);     /* id 17: depth 16, the deepest there is */
    CHECK(deep != NULL);
    if (deep != NULL) { CHECK_EQ(deep->id, 17); CHECK_EQ(deep->parent_id, 16); CHECK_EQ(deep->root_id, 1); }
    const struct ms_open *cut = open_of(&f, o, 32, BASE + 17, 1);      /* id 18 would be depth 17 */
    CHECK(cut != NULL);
    if (cut != NULL) { CHECK_EQ(cut->id, 18); CHECK_EQ(cut->parent_id, 0); CHECK_EQ(cut->root_id, 18); }
    fx_done(&f);
}

static void test_link_two_held_is_a_guess(void)   /* edge case: a thread holds two messages and sends; claim NeverGuess */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    hop(&f, 2.0, 0, C2, 1, S, 1, 2);              /* id 2: S/1 takes a second message before it answered the first */
    hop(&f, 5.0, 0, S, 1, S2, 1, 3);              /* id 3: for which of the two? */
    answer(&f, 9.0, 0, S2, 1, S, 1);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].id, 3);
    CHECK_EQ(f.call[0].parent_id, 2);             /* the message received last */
    CHECK_EQ(f.call[0].root_id, 2);
    CHECK_EQ(f.call[0].guess, 1);
    fx_done(&f);
}

static void test_link_after_the_first_is_answered(void)   /* one message left, but this server has shown it holds two */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    hop(&f, 2.0, 0, C2, 1, S, 1, 2);              /* id 2 */
    answer(&f, 4.0, 0, S, 1, C2, 1);              /* the second one is answered */
    hop(&f, 5.0, 0, S, 1, S2, 1, 3);              /* id 3: S/1 holds only call 1 now */
    answer(&f, 9.0, 0, S2, 1, S, 1);

    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].id, 3);
    CHECK_EQ(f.call[1].parent_id, 1);             /* not 2: that call is over */
    CHECK_EQ(f.call[1].guess, 1);                 /* the process is marked: it does not work one message per thread */
    fx_done(&f);
}

static void test_link_after_thread_moved_cpu(void)     /* the holder is found by its thread, not by its CPU */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    hop(&f, 0.0, 1, C, 1, S, 1, 1);               /* received on cpu 1 */
    ready(&f, 4.0, S, 1);
    running(&f, 4.5, 0, S, 1);                    /* S/1 now runs on cpu 0 */
    smsg(&f, 5.0, 0, 2, S2);
    const struct ms_open *inner = open_of(&f, o, 4, S, 1);
    CHECK(inner != NULL);
    if (inner != NULL) { CHECK_EQ(inner->id, 2); CHECK_EQ(inner->parent_id, 1); CHECK_EQ(inner->root_id, 1); }
    fx_done(&f);
}

static void test_no_link_to_a_dead_client(void)   /* a call whose client thread is dead is nobody's parent */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    dead(&f, 3.0, C, 1);                          /* the client was killed while it waited */
    running(&f, 4.0, 0, S, 1);
    smsg(&f, 5.0, 0, 2, S2);
    const struct ms_open *mine = open_of(&f, o, 4, S, 1);
    CHECK(mine != NULL);
    if (mine != NULL) { CHECK_EQ(mine->parent_id, 0); CHECK_EQ(mine->root_id, mine->id); }
    fx_done(&f);
}

static void test_no_link_after_a_gap(void)        /* edge case: the kernel drops events while a tree is half done */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    gap(&f, 3.0, 9);                              /* the tracker forgets every open call */
    running(&f, 4.0, 0, S, 1);
    smsg(&f, 5.0, 0, 2, S2);
    const struct ms_open *mine = open_of(&f, o, 4, S, 1);
    CHECK(mine != NULL);
    if (mine != NULL) { CHECK_EQ(mine->id, 2); CHECK_EQ(mine->parent_id, 0); CHECK_EQ(mine->root_id, 2); }
    fx_done(&f);
}

static void test_open_call_has_its_link(void)     /* "blocked now" carries the ids too */
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    running(&f, 4.0, 0, S, 1);
    smsg(&f, 5.0, 0, 2, S2);                      /* sent, not received yet */
    blocked(&f, 5.1, S, 1);

    CHECK_EQ(tracker_open(f.tr, o, 4), 2);
    const struct ms_open *top = open_of(&f, o, 4, C, 1), *inner = open_of(&f, o, 4, S, 1);
    CHECK(top != NULL && inner != NULL);
    if (top != NULL) { CHECK_EQ(top->id, 1); CHECK_EQ(top->parent_id, 0); CHECK_EQ(top->root_id, 1); CHECK_EQ(top->knot, 0); }
    if (inner != NULL) { CHECK_EQ(inner->id, 2); CHECK_EQ(inner->parent_id, 1); CHECK_EQ(inner->root_id, 1); CHECK_EQ(inner->knot, 0); }
    fx_done(&f);
}

static void test_finish_carries_the_link(void)    /* also for a call that is handed out at its exit event */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    running(&f, 4.0, 0, S, 1);
    ksend(&f, 4.9, 0, T_DEMO, 0);                 /* S/1 enters MsgSend: id 2 begins here, inside call 1 */
    smsg(&f, 5.0, 0, 2, S2);
    blocked(&f, 5.1, S, 1);
    running(&f, 5.2, 0, S2, 1);
    rmsg(&f, 5.3, 0, 2, S2);
    reply(&f, 55.0, 0, S, 1);
    CHECK_EQ(f.n, 0);                             /* it waits for its exit event */
    ready(&f, 55.1, S, 1);
    running(&f, 55.2, 0, S, 1);
    kexit(&f, 55.3, 0, 0, 0);

    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].has_code, 1);
    CHECK_EQ(f.call[0].id, 2);
    CHECK_EQ(f.call[0].parent_id, 1);
    CHECK_EQ(f.call[0].root_id, 1);
    CHECK_EQ(f.call[0].depth, 1);
    CHECK_EQ(f.call[0].guess, 0);
    CHECK_EQ(f.call[0].handed, 0);
    CHECK_EQ(f.call[0].root_open, 1);
    fx_done(&f);
}

static void test_root_open_is_set_for_a_call_inside(void)   /* the chains view keeps such a call for its top call */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    hop(&f, 5.0, 0, S, 1, S2, 1, 2);
    answer(&f, 9.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].root_open, 1);             /* call 1 is still open */
    answer(&f, 12.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].root_open, 0);             /* a top call has no top call to wait for */
    fx_done(&f);
}

static void test_root_open_is_clear_when_the_top_ended_first(void)   /* edge case: a top call times out while the call inside it still runs; claim NeverLate */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    hop(&f, 5.0, 0, S, 1, S2, 1, 2);
    ready(&f, 100.0, C, 1);                       /* the client gives up: awake with no reply... */
    other(&f, 100.2, C, 1);                       /* ...and on to something else */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].id, 1);
    CHECK_EQ(f.call[0].result, MS_UNBLOCKED);

    answer(&f, 150.0, 0, S2, 1, S, 1);            /* the call inside ends later */
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].id, 2);
    CHECK_EQ(f.call[1].parent_id, 1);
    CHECK_EQ(f.call[1].root_id, 1);
    CHECK_EQ(f.call[1].root_open, 0);             /* nothing to wait for: its top call is over */
    fx_done(&f);
}

static void test_tracker_has(void)
{
    struct fx f; fx_init(&f);
    CHECK_EQ(tracker_has(f.tr, 0), 0);
    CHECK_EQ(tracker_has(f.tr, 1), 0);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    CHECK_EQ(tracker_has(f.tr, 1), 1);
    CHECK_EQ(tracker_has(f.tr, 2), 0);
    CHECK_EQ(tracker_has(f.tr, 0), 0);            /* 0 is "no call", also while entries without an id exist */
    answer(&f, 10.0, 0, S, 1, C, 1);
    CHECK_EQ(tracker_has(f.tr, 1), 0);            /* handed out */
    fx_done(&f);
}

static void test_tracker_has_is_false_after_a_gap(void)     /* claim NeverOrphan: a call dropped without a word */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    CHECK_EQ(tracker_has(f.tr, 1), 1);
    gap(&f, 5.0, 3);
    CHECK_EQ(tracker_has(f.tr, 1), 0);
    CHECK_EQ(f.n, 0);                             /* and it was never handed out */
    fx_done(&f);
}

/* Finding F1 of the Chains model, step for step: a call is shown inside another, though the server had passed
 * that message to another thread. Rule KnownMeansGuess. */
static void test_f1_reply_from_another_thread_marks_the_process(void)
{
    struct fx f; fx_init(&f);
    struct ms_open o[4];
    hop(&f, 0.0, 0, C, 1, S, 2, 1);               /* 1. the client sends; thread 2 of the server receives. id 1 */
                                                  /* 2. thread 2 passes the message to thread 1. The trace shows nothing. */
    hop(&f, 5.0, 0, S, 2, S2, 1, 2);              /* 3. thread 2 sends to the backend, for another reason. id 2 */
    const struct ms_open *inner = open_of(&f, o, 4, S, 2);
    CHECK(inner != NULL);
    if (inner != NULL) CHECK_EQ(inner->parent_id, 1);   /* 4. thread 2 "holds" one message: linked, and nothing says guess yet */

    answer(&f, 10.0, 1, S, 1, C, 1);              /* 5. thread 1 answers the client */
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].id, 1);
    CHECK_EQ(f.call[0].handed, 1);                /* another thread answered than the one that received */

    answer(&f, 20.0, 0, S2, 1, S, 2);             /* 6. the backend call ends: its link is now a guess */
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].id, 2);
    CHECK_EQ(f.call[1].parent_id, 1);
    CHECK_EQ(f.call[1].guess, 1);

    hop(&f, 30.0, 0, C, 1, S, 2, 3);              /* later: thread 2 takes one message and sends. ids 3 and 4 */
    hop(&f, 35.0, 0, S, 2, S2, 1, 4);
    inner = open_of(&f, o, 4, S, 2);
    CHECK(inner != NULL);
    if (inner != NULL) CHECK_EQ(inner->parent_id, 3);
    answer(&f, 40.0, 0, S2, 1, S, 2);
    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[2].id, 4);
    CHECK_EQ(f.call[2].guess, 1);                 /* every later link through this server is a guess */
    fx_done(&f);
}

static void test_two_held_marks_the_process(void)      /* sign 2 */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    hop(&f, 2.0, 0, C2, 1, S, 1, 2);              /* id 2: S/1 holds two */
    answer(&f, 4.0, 0, S, 1, C2, 1);
    answer(&f, 5.0, 0, S, 1, C, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[0].handed, 0);
    CHECK_EQ(f.call[1].handed, 0);

    hop(&f, 10.0, 0, C, 1, S, 1, 3);              /* id 3: one message, held alone */
    hop(&f, 12.0, 0, S, 1, S2, 1, 4);             /* id 4 */
    answer(&f, 14.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[2].parent_id, 3);
    CHECK_EQ(f.call[2].guess, 1);                 /* this server has shown that it does not work one message at a time */
    fx_done(&f);
}

static void test_reply_to_unseen_call_marks_the_process(void)   /* sign 3 */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1: S/1 holds a message msgscope saw */
    running(&f, 3.0, 0, S, 1);
    reply(&f, 3.1, 0, C2, 1);                     /* S/1 answers a call msgscope never saw start: it held that one too */
    CHECK_EQ(tracker_counts(f.tr)->partial, 1);
    hop(&f, 5.0, 0, S, 1, S2, 1, 2);              /* id 2 */
    answer(&f, 9.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].parent_id, 1);
    CHECK_EQ(f.call[0].guess, 1);
    fx_done(&f);
}

static void test_reply_to_unseen_call_with_nothing_held_marks_nothing(void)   /* msgscope started in the middle of a call */
{
    struct fx f; fx_init(&f);
    running(&f, 0.0, 0, S, 1);
    reply(&f, 0.1, 0, C2, 1);                     /* the end of a call from before msgscope started. S/1 holds nothing we know of. */
    hop(&f, 5.0, 0, C, 1, S, 1, 1);               /* id 1 */
    hop(&f, 7.0, 0, S, 1, S2, 1, 2);              /* id 2 */
    answer(&f, 9.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].parent_id, 1);
    CHECK_EQ(f.call[0].guess, 0);
    fx_done(&f);
}

static void test_marked_process_gives_guesses(void)    /* the mark is the process's, not the thread's; another server is not touched */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1, received by S/1 */
    answer(&f, 2.0, 0, S, 2, C, 1);               /* answered by S/2: S is marked */
    CHECK_EQ(f.call[0].handed, 1);

    hop(&f, 10.0, 0, C2, 1, S, 3, 2);             /* id 2: a third thread of S takes one message... */
    hop(&f, 12.0, 0, S, 3, S2, 1, 3);             /* id 3: ...and sends */
    hop(&f, 13.0, 0, S2, 1, OTHER, 1, 4);         /* id 4: S2/1 holds exactly one message and sends. S2 is not marked. */
    answer(&f, 14.0, 0, OTHER, 1, S2, 1);
    answer(&f, 15.0, 0, S2, 1, S, 3);
    CHECK_EQ(f.n, 3);
    CHECK_EQ(f.call[1].id, 4);
    CHECK_EQ(f.call[1].parent_id, 3);
    CHECK_EQ(f.call[1].guess, 0);
    CHECK_EQ(f.call[2].id, 3);
    CHECK_EQ(f.call[2].parent_id, 2);
    CHECK_EQ(f.call[2].guess, 1);
    fx_done(&f);
}

static void test_mark_goes_with_the_process(void)      /* a new program with the same process id starts clean */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    answer(&f, 2.0, 0, S, 2, C, 1);               /* S is marked */
    proc_gone(&f, 5.0, S);

    hop(&f, 10.0, 0, C, 1, S, 1, 2);              /* id 2 */
    hop(&f, 12.0, 0, S, 1, S2, 1, 3);             /* id 3 */
    answer(&f, 14.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].parent_id, 2);
    CHECK_EQ(f.call[1].guess, 0);
    fx_done(&f);
}

static void test_marks_go_at_a_gap(void)          /* after dropped events the end of a process may have been missed */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);               /* id 1 */
    answer(&f, 2.0, 0, S, 2, C, 1);               /* S is marked */
    gap(&f, 5.0, 4);

    hop(&f, 10.0, 0, C, 1, S, 1, 2);              /* id 2 */
    hop(&f, 12.0, 0, S, 1, S2, 1, 3);             /* id 3 */
    answer(&f, 14.0, 0, S2, 1, S, 1);
    CHECK_EQ(f.n, 2);
    CHECK_EQ(f.call[1].parent_id, 2);
    CHECK_EQ(f.call[1].guess, 0);
    fx_done(&f);
}

/* ---------------------------------------------------------------- deadlocks
 *
 * A blocked call is stuck when every live thread of
 * the server it waits on is stuck too. Stuck calls that hang together are a
 * knot. Rule AlarmIsReal of docs/models/Chains.tla.
 */
enum { A = 7001, B = 7002, X = 7003, Y = 7004 };

/* The knot number of this client thread's open call; -1 when it has none. */
static int knot_of(struct fx *f, int cpid, int ctid)
{
    struct ms_open o[16];
    const struct ms_open *mine = open_of(f, o, 16, cpid, ctid);
    return mine != NULL ? mine->knot : -1;
}

/* Thread cpid/ctid, on cpu, sends to spid, and nobody receives. Ends send-blocked. */
static void send_only(struct fx *f, double t, int cpu, int cpid, int ctid, int spid, int64_t rcvid)
{
    running(f, t, cpu, cpid, ctid);
    smsg(f, t + 0.1, cpu, rcvid, spid);
    blocked(f, t + 0.2, cpid, ctid);
}

static void test_thread_joins_at_its_first_event(void)
{
    struct fx f; fx_init(&f);
    CHECK_EQ(tracker_threads(f.tr, 0), 0);
    other(&f, 0.0, A, 1);                         /* receive-blocked: any thread state will do */
    ready(&f, 0.1, A, 2);
    running(&f, 0.2, 0, B, 1);
    created(&f, 0.3, B, 5);
    blocked(&f, 0.4, B, 6);
    running(&f, 0.5, 1, A, 1);                    /* the same thread again: counted once */
    CHECK_EQ(tracker_threads(f.tr, A), 2);
    CHECK_EQ(tracker_threads(f.tr, B), 3);
    CHECK_EQ(tracker_threads(f.tr, X), 0);
    CHECK_EQ(tracker_threads(f.tr, 0), 5);
    fx_done(&f);
}

static void test_thread_leaves_when_dead(void)
{
    struct fx f; fx_init(&f);
    other(&f, 0.0, A, 1);
    other(&f, 0.1, A, 2);
    dead(&f, 1.0, A, 2);
    CHECK_EQ(tracker_threads(f.tr, A), 1);
    dead(&f, 1.1, A, 9);                          /* a thread we never saw alive */
    CHECK_EQ(tracker_threads(f.tr, A), 1);
    ready(&f, 2.0, A, 2);                         /* the id is used again: a new thread */
    CHECK_EQ(tracker_threads(f.tr, A), 2);
    fx_done(&f);
}

static void test_threads_leave_with_the_process(void)
{
    struct fx f; fx_init(&f);
    other(&f, 0.0, A, 1);
    other(&f, 0.1, A, 2);
    other(&f, 0.2, B, 1);
    proc_gone(&f, 1.0, A);
    CHECK_EQ(tracker_threads(f.tr, A), 0);
    CHECK_EQ(tracker_threads(f.tr, B), 1);
    fx_done(&f);
}

static void test_threads_stay_after_a_gap(void)   /* threads do not vanish because events were dropped */
{
    struct fx f; fx_init(&f);
    other(&f, 0.0, A, 1);
    other(&f, 0.1, B, 1);
    gap(&f, 1.0, 7);
    CHECK_EQ(tracker_threads(f.tr, 0), 2);
    fx_done(&f);
}

static void test_knot_two_servers_call_each_other(void)    /* edge case; claim NeverAlarm */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, A, 1, B, 1, 1);               /* A/1 waits for B/1's reply */
    CHECK_EQ(knot_of(&f, A, 1), 0);               /* B/1 is free: it can answer */
    send_only(&f, 5.0, 0, B, 1, A, 2);            /* B/1 sends to A. A's only thread is waiting: it cannot receive. */
    CHECK_EQ(open_count(&f), 2);
    CHECK_EQ(knot_of(&f, A, 1), 1);
    CHECK_EQ(knot_of(&f, B, 1), 1);
    fx_done(&f);
}

static void test_knot_of_three_with_a_waiting_client(void) /* the demo: client > relay > server > relay */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, A, 1, 1);               /* the client waits on the relay */
    hop(&f, 2.0, 0, A, 1, B, 1, 2);               /* the relay waits on the server */
    CHECK_EQ(knot_of(&f, C, 1), 0);
    CHECK_EQ(knot_of(&f, A, 1), 0);
    send_only(&f, 4.0, 0, B, 1, A, 3);            /* the server calls the relay back */
    CHECK_EQ(open_count(&f), 3);
    CHECK_EQ(knot_of(&f, C, 1), 1);               /* the client is stuck behind them: the same knot */
    CHECK_EQ(knot_of(&f, A, 1), 1);
    CHECK_EQ(knot_of(&f, B, 1), 1);
    fx_done(&f);
}

/* Finding F2 of the Chains model, step for step: the alarm must not fire while a free thread of the server
 * can still take the message. Rule AlarmIsReal. */
static void test_f2_free_thread_means_no_knot(void)
{
    struct fx f; fx_init(&f);
    other(&f, 0.0, S, 1);                         /* the server has two threads; thread 1 waits in MsgReceive */
    send_only(&f, 1.0, 0, B, 1, S, 1);            /* 1. the backend's only thread sends to the server. Nobody has taken it yet. */
    send_only(&f, 2.0, 1, S, 2, B, 2);            /* 2. thread 2 of the server sends to the backend, whose thread is blocked */
    CHECK_EQ(open_count(&f), 2);
    CHECK_EQ(knot_of(&f, B, 1), 0);               /* 3. a loop of blocked threads, but no deadlock: */
    CHECK_EQ(knot_of(&f, S, 2), 0);
    running(&f, 3.0, 0, S, 1);                    /* 4. thread 1 is free. It takes the backend's message and answers. */
    rmsg(&f, 3.1, 0, 1, S);
    reply(&f, 3.2, 0, B, 1);
    CHECK_EQ(f.n, 1);
    CHECK_EQ(f.call[0].cpid, B);

    dead(&f, 10.0, S, 1);                         /* the same loop with thread 1 gone is a deadlock */
    send_only(&f, 11.0, 0, B, 1, S, 3);
    CHECK_EQ(knot_of(&f, B, 1), 1);
    CHECK_EQ(knot_of(&f, S, 2), 1);
    fx_done(&f);
}

static void test_no_knot_when_the_server_is_only_slow(void)     /* edge case */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, C, 1, S, 1, 1);
    other(&f, 1.0, S, 1);                         /* the server sleeps, or computes: it is not blocked in a call */
    feed(&f, MS_OTHER_STATE, 5000.0, 0, OTHER, 1, 0, 0);    /* five seconds later */
    CHECK_EQ(open_count(&f), 1);
    CHECK_EQ(knot_of(&f, C, 1), 0);
    fx_done(&f);
}

static void test_no_knot_for_a_server_with_no_known_thread(void)    /* edge case */
{
    struct fx f; fx_init(&f);
    send_only(&f, 0.0, 0, C, 1, S, 1);            /* no thread of S was ever seen: nothing says they are all stuck */
    CHECK_EQ(tracker_threads(f.tr, S), 0);
    CHECK_EQ(knot_of(&f, C, 1), 0);
    fx_done(&f);
}

static void test_two_knots_get_two_numbers(void)  /* the knot with the oldest call is number 1 */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, X, 1, Y, 1, 1);               /* the older pair */
    hop(&f, 1.0, 1, A, 1, B, 1, 2);
    send_only(&f, 2.0, 1, B, 1, A, 3);            /* A and B are stuck first... */
    CHECK_EQ(knot_of(&f, A, 1), 1);
    CHECK_EQ(knot_of(&f, X, 1), 0);
    send_only(&f, 3.0, 0, Y, 1, X, 4);            /* ...then X and Y, whose first call is older */
    CHECK_EQ(knot_of(&f, X, 1), 1);
    CHECK_EQ(knot_of(&f, Y, 1), 1);
    CHECK_EQ(knot_of(&f, A, 1), 2);
    CHECK_EQ(knot_of(&f, B, 1), 2);
    fx_done(&f);
}

static void test_self_send_is_a_knot(void)        /* a one-thread program that sends to its own channel */
{
    struct fx f; fx_init(&f);
    send_only(&f, 0.0, 0, A, 1, A, 1);
    CHECK_EQ(knot_of(&f, A, 1), 1);
    created(&f, 1.0, A, 2);                       /* a second thread could receive it */
    CHECK_EQ(knot_of(&f, A, 1), 0);
    fx_done(&f);
}

static void test_no_knot_once_a_client_wakes(void)     /* a timeout is about to end it */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, A, 1, B, 1, 1);
    send_only(&f, 5.0, 0, B, 1, A, 2);
    CHECK_EQ(knot_of(&f, A, 1), 1);
    ready(&f, 300.0, B, 1);                       /* B/1's send timed out: it is awake, with no reply */
    CHECK_EQ(open_count(&f), 1);                  /* its call is no longer "blocked now" */
    CHECK_EQ(knot_of(&f, A, 1), 0);               /* and B/1 can go on to answer A */
    fx_done(&f);
}

static void test_open_count_needs_no_buffer(void) /* asking only for the number still works */
{
    struct fx f; fx_init(&f);
    hop(&f, 0.0, 0, A, 1, B, 1, 1);
    send_only(&f, 5.0, 0, B, 1, A, 2);
    CHECK_EQ(tracker_open(f.tr, NULL, 0), 2);
    struct ms_open one[1];
    CHECK_EQ(tracker_open(f.tr, one, 1), 2);      /* more than fit: the number is still the whole */
    CHECK_EQ(one[0].knot, 1);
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
    RUN(test_call_has_an_id);
    RUN(test_ids_count_up_in_start_order);
    RUN(test_id_is_kept_from_entry_to_send);
    RUN(test_link_one_held);
    RUN(test_link_none_held);
    RUN(test_link_three_deep);
    RUN(test_link_depth_is_cut_at_16);
    RUN(test_link_two_held_is_a_guess);
    RUN(test_link_after_the_first_is_answered);
    RUN(test_link_after_thread_moved_cpu);
    RUN(test_no_link_to_a_dead_client);
    RUN(test_no_link_after_a_gap);
    RUN(test_open_call_has_its_link);
    RUN(test_finish_carries_the_link);
    RUN(test_root_open_is_set_for_a_call_inside);
    RUN(test_root_open_is_clear_when_the_top_ended_first);
    RUN(test_tracker_has);
    RUN(test_tracker_has_is_false_after_a_gap);
    RUN(test_f1_reply_from_another_thread_marks_the_process);
    RUN(test_two_held_marks_the_process);
    RUN(test_reply_to_unseen_call_marks_the_process);
    RUN(test_reply_to_unseen_call_with_nothing_held_marks_nothing);
    RUN(test_marked_process_gives_guesses);
    RUN(test_mark_goes_with_the_process);
    RUN(test_marks_go_at_a_gap);
    RUN(test_thread_joins_at_its_first_event);
    RUN(test_thread_leaves_when_dead);
    RUN(test_threads_leave_with_the_process);
    RUN(test_threads_stay_after_a_gap);
    RUN(test_knot_two_servers_call_each_other);
    RUN(test_knot_of_three_with_a_waiting_client);
    RUN(test_f2_free_thread_means_no_knot);
    RUN(test_no_knot_when_the_server_is_only_slow);
    RUN(test_no_knot_for_a_server_with_no_known_thread);
    RUN(test_two_knots_get_two_numbers);
    RUN(test_self_send_is_a_knot);
    RUN(test_no_knot_once_a_client_wakes);
    RUN(test_open_count_needs_no_buffer);
    return T_DONE("test_tracker");
}
