/*
 * Tests for the trace source: starting a child, reading its pipe,
 * noticing when it cannot start, and stopping it.
 *
 * Runs on any machine, from the top of the repo: make host-test
 * The scripts in tests/fake/ stand in for tracelogger.
 */
#include "t.h"
#include "../src/source.h"

#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>

static unsigned long long events, sends;
static void on_event(const struct ms_event *ev, void *user)
{
    (void)user;
    events++;
    if (ev->type == MS_SMSG) sends++;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static const char *const OK[]      = { "/bin/sh", "tests/fake/tracelogger_ok.sh", NULL };
static const char *const BUSY[]    = { "/bin/sh", "tests/fake/tracelogger_busy.sh", NULL };
static const char *const FOREVER[] = { "/bin/sh", "tests/fake/tracelogger_forever.sh", NULL };
static const char *const MISSING[] = { "tests/fake/no-such-program", NULL };

static int gone(int pid) { return pid > 0 && kill(pid, 0) == -1; }

static void test_live_run_reads_the_childs_pipe(void)
{
    struct source_opts o = { NULL, OK, NULL };
    events = sends = 0;
    CHECK_EQ(source_start(&o), 0);
    int pid = source_child_pid();
    CHECK(pid > 0);
    CHECK(source_info() == NULL);                  /* nothing read yet */
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK(source_error() == NULL);
    CHECK_EQ(sends, 602);                          /* the whole recorded trace came through */
    CHECK(source_info() != NULL);
    if (source_info() != NULL) CHECK_EQ(source_info()->cpus, 2);
    source_stop();
    CHECK_EQ(source_child_pid(), 0);
    CHECK(gone(pid));                              /* no child left behind */
    source_stop();                                 /* twice is fine */
}

/* At start, msgscope must not hang when tracelogger cannot start. Rule NoHang. */
static void test_f3_start_does_not_hang_when_tracelogger_fails(void)
{
    struct source_opts o = { NULL, BUSY, NULL };
    events = 0;
    double t0 = now_s();
    CHECK_EQ(source_start(&o), 0);                 /* 1. the pipe is made and the child is started */
    int pid = source_child_pid();
    int rc = source_run(on_event, NULL);           /* 2. the child exits and never writes */
    double took = now_s() - t0;
    CHECK_EQ(rc, -1);                              /* 3. the read ends; we do not wait for a writer */
    CHECK(took < 5.0);                             /* 4. at once, not forever (alarm() below ends a real hang) */
    CHECK(source_error() != NULL);
    if (source_error() != NULL) CHECK(strstr(source_error(), "could not start") != NULL);
    CHECK_EQ(events, 0);
    source_stop();
    CHECK(gone(pid));
}

static void test_program_that_does_not_exist(void)
{
    struct source_opts o = { NULL, MISSING, NULL };
    events = 0;
    int rc = source_start(&o);
    if (rc == 0) rc = source_run(on_event, NULL);  /* some systems only notice when the child fails to exec */
    CHECK_EQ(rc, -1);
    CHECK(source_error() != NULL);
    CHECK_EQ(events, 0);
    source_stop();
    CHECK_EQ(source_child_pid(), 0);
}

static void on_alarm(int sig) { (void)sig; source_interrupt(); }

/* Ctrl+C: the handler calls source_interrupt(). The child is told to stop, the stream ends,
 * source_run returns, and nothing is left behind. Rule NoOrphanLogger. */
static void test_interrupt_stops_a_running_child(void)
{
    struct source_opts o = { NULL, FOREVER, NULL };
    events = sends = 0;
    CHECK_EQ(source_start(&o), 0);
    int pid = source_child_pid();
    signal(SIGALRM, on_alarm);
    double t0 = now_s();
    alarm(1);                                      /* "Ctrl+C" after one second */
    CHECK_EQ(source_run(on_event, NULL), 0);
    double took = now_s() - t0;
    CHECK(took >= 0.9 && took < 4.0);
    CHECK_EQ(sends, 602);                          /* what was written before the stop is not lost */
    source_stop();
    CHECK(gone(pid));
    CHECK_EQ(source_child_pid(), 0);
    signal(SIGALRM, SIG_DFL);
}

static void test_stop_without_run_ends_the_child(void)
{
    struct source_opts o = { NULL, FOREVER, NULL };
    CHECK_EQ(source_start(&o), 0);
    int pid = source_child_pid();
    CHECK(pid > 0 && !gone(pid));
    source_stop();
    CHECK(gone(pid));
}

static void test_replay_a_file(void)
{
    struct source_opts o = { "tests/fixtures/t3a.kev", NULL, NULL };
    events = sends = 0;
    CHECK_EQ(source_start(&o), 0);
    CHECK_EQ(source_child_pid(), 0);               /* a replay starts no child */
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK_EQ(sends, 602);
    source_stop();
}

/* The caller writes its output once per chunk of the stream, not once per line. */
static unsigned long long batches, events_at_last_batch;
static void on_batch(void *user) { (void)user; batches++; events_at_last_batch = events; }

static void test_batch_callback(void)
{
    struct source_opts o = { NULL, OK, NULL };
    events = sends = batches = events_at_last_batch = 0;
    source_on_batch(on_batch, NULL);
    CHECK_EQ(source_start(&o), 0);
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK(batches >= 1);
    CHECK(batches < 200);                          /* per chunk of the stream, far fewer than the 8,000 events */
    CHECK_EQ(events_at_last_batch, events);        /* the last one comes after the last event */
    source_stop();
    source_on_batch(NULL, NULL);
}

/* ---------------------------------------------------------------- the on_header hook
 * msgscope uses it to ask the kernel for the send events, once tracelogger has started to write. */
static int header_calls, header_had_info;
static void on_header(void)
{
    header_calls++;
    header_had_info = source_info() != NULL;      /* the header is read by the time we are called */
}

static void test_on_header_is_called_once_in_a_live_run(void)
{
    struct source_opts o = { NULL, OK, on_header };
    events = sends = 0; header_calls = header_had_info = 0;
    CHECK_EQ(source_start(&o), 0);
    CHECK_EQ(header_calls, 0);                     /* not at start: nothing is read yet */
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK_EQ(header_calls, 1);                     /* once, however many chunks the stream came in */
    CHECK_EQ(header_had_info, 1);
    CHECK_EQ(sends, 602);
    source_stop();

    struct source_opts none = { NULL, OK, NULL };  /* no hook: nothing is called, nothing breaks */
    header_calls = 0;
    CHECK_EQ(source_start(&none), 0);
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK_EQ(header_calls, 0);
    source_stop();
}

static void test_on_header_is_not_called_on_a_replay(void)
{
    struct source_opts o = { "tests/fixtures/t3a.kev", NULL, on_header };
    events = sends = 0; header_calls = 0;
    CHECK_EQ(source_start(&o), 0);
    CHECK_EQ(source_run(on_event, NULL), 0);
    CHECK_EQ(sends, 602);
    CHECK_EQ(header_calls, 0);                     /* a file is not a running tracelogger: there is nothing to ask the kernel */
    source_stop();
}

static void test_on_header_is_not_called_when_tracelogger_fails(void)
{
    struct source_opts o = { NULL, BUSY, on_header };
    header_calls = 0;
    CHECK_EQ(source_start(&o), 0);
    CHECK_EQ(source_run(on_event, NULL), -1);
    CHECK_EQ(header_calls, 0);                     /* no header ever came */
    source_stop();
}

static void test_replay_bad_files(void)
{
    struct source_opts missing = { "tests/fixtures/no-such-file.kev", NULL, NULL };
    CHECK_EQ(source_start(&missing), -1);
    CHECK(source_error() != NULL);
    source_stop();

    struct source_opts not_a_trace = { "Makefile", NULL, NULL };
    events = 0;
    CHECK_EQ(source_start(&not_a_trace), 0);
    CHECK_EQ(source_run(on_event, NULL), -1);
    CHECK(source_error() != NULL);
    CHECK_EQ(events, 0);
    source_stop();
}

static void hang(int sig) { (void)sig; printf("FAIL: a test hung for 30 seconds\n"); _exit(1); }

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = hang;
    sigaction(SIGVTALRM, &sa, NULL);               /* a watchdog that does not use alarm(): the tests use that */
    {
        timer_t t;
        struct sigevent se;
        memset(&se, 0, sizeof(se));
        se.sigev_notify = SIGEV_SIGNAL;
        se.sigev_signo = SIGVTALRM;
        struct itimerspec its = { { 0, 0 }, { 30, 0 } };
        if (timer_create(CLOCK_MONOTONIC, &se, &t) == 0) timer_settime(t, 0, &its, NULL);
    }

    RUN(test_live_run_reads_the_childs_pipe);
    RUN(test_f3_start_does_not_hang_when_tracelogger_fails);
    RUN(test_program_that_does_not_exist);
    RUN(test_interrupt_stops_a_running_child);
    RUN(test_stop_without_run_ends_the_child);
    RUN(test_replay_a_file);
    RUN(test_batch_callback);
    RUN(test_on_header_is_called_once_in_a_live_run);
    RUN(test_on_header_is_not_called_on_a_replay);
    RUN(test_on_header_is_not_called_when_tracelogger_fails);
    RUN(test_replay_bad_files);
    return T_DONE("test_source");
}
