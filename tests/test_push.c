/*
 * Tests for the sender.
 *
 * Runs on any machine, from the top of the repo: make host-test
 *
 * A small HTTP server inside this program stands in for the fleet server. It
 * can hold its answers, close a connection without answering, and refuse a
 * batch. test_f2_... replays the trace the model checker found.
 */
#include "t.h"
#include "../src/push.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* ---------------------------------------------------------------- the stand-in server */

static struct srv {
    int             lfd, port;
    pthread_t       th;
    atomic_int      running;
    atomic_int      gate;              /* hold every answer until this is 0 again */
    atomic_int      tail_s;            /* what every 200 answer says in tail_s: the seconds of tail that are left */
    atomic_int      slow_ms;           /* every answer takes this long */
    int             no_answer_first;   /* close this many connections without an answer */
    int             error_first;       /* answer 500 to this many requests */
    uint64_t        refuse_seq;        /* answer 400 to the batch with this number */
    pthread_mutex_t mu;
    uint64_t        got[256];          /* the batch number of every request, in the order they came */
    int             n_got;
    uint64_t        took[256];         /* of those, the ones answered with 200 */
    int             n_took;
} srv = { .lfd = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

static void serve_one(int fd)
{
    char   req[8192];
    size_t n = 0, want = 0;
    char  *body = NULL;
    for (;;) {                                           /* read the headers, then as many bytes as Content-Length says */
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 2000) != 1) break;
        ssize_t r = read(fd, req + n, sizeof(req) - 1 - n);
        if (r <= 0) break;
        n += (size_t)r;
        req[n] = '\0';
        if (body == NULL && (body = strstr(req, "\r\n\r\n")) != NULL) {
            body += 4;
            const char *cl = strstr(req, "Content-Length:");
            want = cl != NULL ? (size_t)strtoul(cl + 15, NULL, 10) : 0;
        }
        if (body != NULL && n - (size_t)(body - req) >= want) break;
    }
    if (body == NULL) return;

    const char *s = strstr(body, "\"seq\":");
    uint64_t    seq = s != NULL ? strtoull(s + 6, NULL, 10) : 0;
    pthread_mutex_lock(&srv.mu);
    if (srv.n_got < 256) srv.got[srv.n_got++] = seq;
    int no_answer = srv.no_answer_first > 0 ? srv.no_answer_first-- : 0;
    pthread_mutex_unlock(&srv.mu);
    if (no_answer) return;                               /* the caller closes: the client gets no answer */

    while (srv.gate && srv.running) sleep_ms(5);         /* the answer is held */
    if (srv.slow_ms > 0) sleep_ms(srv.slow_ms);

    int code = 200;
    pthread_mutex_lock(&srv.mu);
    if (srv.error_first > 0) { srv.error_first--; code = 500; }
    else if (srv.refuse_seq != 0 && seq == srv.refuse_seq) code = 400;
    if (code == 200 && srv.n_took < 256) srv.took[srv.n_took++] = seq;
    pthread_mutex_unlock(&srv.mu);

    char ans[96];
    if (code == 200) snprintf(ans, sizeof(ans), "{\"ok\":true,\"tail_s\":%d}\n", (int)srv.tail_s);
    else             snprintf(ans, sizeof(ans), "{\"ok\":false,\"error\":\"test\"}\n");
    char out[256];
    int  len = snprintf(out, sizeof(out), "HTTP/1.1 %d X\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                        code, strlen(ans), ans);
    if (send(fd, out, (size_t)len, MSG_NOSIGNAL) < 0) { /* the client gave up: fine */ }
}

static void *srv_loop(void *arg)
{
    (void)arg;
    while (srv.running) {
        struct pollfd p = { srv.lfd, POLLIN, 0 };
        if (poll(&p, 1, 50) != 1) continue;
        int fd = accept(srv.lfd, NULL, NULL);
        if (fd == -1) continue;
        serve_one(fd);
        close(fd);
    }
    return NULL;
}

/* Starts the server on `port`, or on any free port when port is 0. */
static void srv_start(int port)
{
    srv.gate = 0; srv.no_answer_first = 0; srv.error_first = 0; srv.refuse_seq = 0; srv.tail_s = 0; srv.slow_ms = 0;
    srv.n_got = srv.n_took = 0;
    srv.lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv.lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((unsigned short)port);
    if (bind(srv.lfd, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(srv.lfd, 16) != 0) { perror("test server"); exit(1); }
    socklen_t al = sizeof(a);
    getsockname(srv.lfd, (struct sockaddr *)&a, &al);
    srv.port = ntohs(a.sin_port);
    srv.running = 1;
    pthread_create(&srv.th, NULL, srv_loop, NULL);
}

static void srv_stop(void)
{
    if (srv.lfd == -1) return;
    srv.running = 0;
    srv.gate = 0;
    pthread_join(srv.th, NULL);
    close(srv.lfd);
    srv.lfd = -1;
}

static int srv_got(void)  { pthread_mutex_lock(&srv.mu); int n = srv.n_got;  pthread_mutex_unlock(&srv.mu); return n; }
static int srv_took(void) { pthread_mutex_lock(&srv.mu); int n = srv.n_took; pthread_mutex_unlock(&srv.mu); return n; }

/* ---------------------------------------------------------------- helpers */

static void start_sender(void)
{
    char url[64], err[160];
    struct push_url u;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d", srv.port);
    CHECK_EQ(push_parse_url(url, &u, err, sizeof(err)), 0);
    CHECK_EQ(push_start(&u), 0);
}

/* A batch with this number: the sender takes the text and frees it. */
static void submit(uint64_t seq, int may_wait)
{
    char *t = malloc(128);
    int   len = snprintf(t, 128, "{\"k\":\"hello\",\"v\":1,\"device\":\"t\",\"run\":\"r\",\"seq\":%llu}\n", (unsigned long long)seq);
    push_submit(t, (size_t)len, seq, may_wait);
}

static uint64_t sent(void)    { struct push_counts c; push_get_counts(&c); return c.sent; }
static uint64_t dropped(void) { struct push_counts c; push_get_counts(&c); return c.dropped; }
static uint64_t tries(void)   { struct push_counts c; push_get_counts(&c); return c.tries; }

/* Waits until fn() is at least `want`, for at most timeout_ms. 1 when it got there. */
static int until_int(int (*fn)(void), int want, int timeout_ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < timeout_ms; sleep_ms(5)) if (fn() >= want) return 1;
    return fn() >= want;
}
static int until_u64(uint64_t (*fn)(void), uint64_t want, int timeout_ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < timeout_ms; sleep_ms(5)) if (fn() >= want) return 1;
    return fn() >= want;
}

/* ---------------------------------------------------------------- the URL and the device's name */

static void test_push_parse_url(void)
{
    struct push_url u;
    char err[200];

    CHECK_EQ(push_parse_url("http://192.168.122.1:8080", &u, err, sizeof(err)), 0);
    CHECK_STR(u.host, "192.168.122.1");
    CHECK_STR(u.port, "8080");
    CHECK_STR(u.path, "/ingest");                 /* where the fleet server takes batches */

    CHECK_EQ(push_parse_url("http://fleet.example:9000/in/here", &u, err, sizeof(err)), 0);
    CHECK_STR(u.host, "fleet.example");
    CHECK_STR(u.port, "9000");
    CHECK_STR(u.path, "/in/here");

    CHECK_EQ(push_parse_url("http://localhost", &u, err, sizeof(err)), 0);
    CHECK_STR(u.port, "80");
    CHECK_EQ(push_parse_url("http://localhost:8080/", &u, err, sizeof(err)), 0);
    CHECK_STR(u.path, "/ingest");                 /* a bare "/" means the default too */

    /* edge case: --push https://... Phase 1 speaks plain HTTP only, and says so. */
    CHECK_EQ(push_parse_url("https://fleet.example:443", &u, err, sizeof(err)), -1);
    CHECK(strstr(err, "https") != NULL && strstr(err, "http://") != NULL);

    static const char *const bad[] = { "", "192.168.122.1:8080", "ftp://host:21", "http://", "http://:8080", "http://host:",
                                       "http://host:0", "http://host:99999", "http://host:80a", "http://ho st:80" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        err[0] = '\0';
        if (push_parse_url(bad[i], &u, err, sizeof(err)) != -1) { printf("    FAIL: \"%s\" was taken as a URL\n", bad[i]); t_cur++; }
        CHECK(err[0] != '\0');                    /* and it says what is wrong */
    }
    char longhost[400] = "http://";
    memset(longhost + 7, 'a', 300);
    strcpy(longhost + 307, ":80");
    CHECK_EQ(push_parse_url(longhost, &u, err, sizeof(err)), -1);
}

static void test_push_device_name(void)          /* the hostname, and --device overrides it */
{
    char name[128], host[128] = "";
    gethostname(host, sizeof(host));

    push_device_name("car-2", name, sizeof(name));
    CHECK_STR(name, "car-2");
    push_device_name(NULL, name, sizeof(name));
    CHECK(name[0] != '\0');
    if (host[0] != '\0') CHECK(strncmp(name, host, 64) == 0);
    push_device_name("", name, sizeof(name));     /* an empty flag is no name */
    CHECK(name[0] != '\0');

    char longname[100];
    memset(longname, 'x', 99);
    longname[99] = '\0';
    push_device_name(longname, name, sizeof(name));
    CHECK_EQ(strlen(name), 64);                   /* the server takes at most 64 */

    char run[64], run2[64];
    push_run_id(run, sizeof(run));
    push_run_id(run2, sizeof(run2));
    CHECK_EQ(strlen(run), 26);                    /* three parts of 8: the clock, the process id, and one that differs from boot to boot */
    CHECK(run[8] == '-' && run[17] == '-');
    CHECK_EQ(strspn(run, "0123456789abcdef-"), strlen(run));
    CHECK_STR(run2, run);                         /* the same for the whole run of this process */
}

/* ---------------------------------------------------------------- the sender */

static void test_push_delivers_in_order(void)
{
    srv_start(0);
    push_set_limits(2000, 50, 200, PUSH_QUEUE_MAX);
    start_sender();
    for (uint64_t i = 1; i <= 5; i++) submit(i, 0);
    CHECK(until_u64(sent, 5, 3000));
    CHECK_EQ(srv_took(), 5);
    for (int i = 0; i < 5; i++) CHECK_EQ(srv.took[i], (uint64_t)i + 1);
    CHECK_EQ(dropped(), 0);
    CHECK_EQ(tries(), 5);
    push_stop(500);
    push_stop(500);                               /* twice is fine */
    CHECK_EQ(sent(), 5);                          /* the counts stay readable after the stop */
    srv_stop();
}

static void test_push_retries_after_no_answer(void)   /* edge case: the answer to a batch is lost */
{
    srv_start(0);
    srv.no_answer_first = 2;                      /* twice the connection is closed with no answer... */
    srv.error_first = 1;                          /* ...then once the server says 500 */
    push_set_limits(500, 30, 100, PUSH_QUEUE_MAX);
    start_sender();
    submit(1, 0);
    submit(2, 0);
    CHECK(until_u64(sent, 2, 5000));
    CHECK_EQ(srv_got(), 5);                       /* batch 1 came four times, batch 2 once */
    CHECK_EQ(srv.got[0], 1);
    CHECK_EQ(srv.got[3], 1);
    CHECK_EQ(srv.got[4], 2);                      /* batch 2 was never sent ahead of batch 1 */
    CHECK_EQ(srv_took(), 2);
    CHECK_EQ(dropped(), 0);
    CHECK_EQ(tries(), 5);
    push_stop(500);
    srv_stop();
}

static void test_push_drops_on_400(void)         /* edge case: a batch the server will not take */
{
    srv_start(0);
    srv.refuse_seq = 2;
    push_set_limits(2000, 30, 100, PUSH_QUEUE_MAX);
    start_sender();
    for (uint64_t i = 1; i <= 3; i++) submit(i, 0);
    CHECK(until_u64(sent, 2, 3000));
    CHECK(until_u64(dropped, 1, 1000));
    sleep_ms(250);                                /* time for a wrong retry to show up */
    CHECK_EQ(srv_got(), 3);                       /* batch 2 was tried once, not forever */
    CHECK_EQ(srv_took(), 2);
    CHECK_EQ(srv.took[0], 1);
    CHECK_EQ(srv.took[1], 3);                     /* and the next one went through */
    CHECK_EQ(dropped(), 1);
    push_stop(500);
    srv_stop();
}

static void test_push_submit_never_waits(void)   /* rule NeverWaits: the trace is read on, whatever the server does */
{
    srv_start(0);
    srv.gate = 1;                                 /* the server takes requests and answers none */
    push_set_limits(5000, 1000, 10000, PUSH_QUEUE_MAX);
    start_sender();
    submit(1, 0);
    CHECK(until_int(srv_got, 1, 2000));           /* batch 1 is being sent, and stuck */

    double t0 = now_ms();
    for (uint64_t i = 2; i <= 50; i++) submit(i, 0);
    double took = now_ms() - t0;
    CHECK(took < 50.0);                           /* 49 submits, no waiting on the network */
    CHECK_EQ(dropped(), 50 - PUSH_QUEUE_MAX);     /* the queue holds 30: the 20 oldest that waited are counted as dropped */
    CHECK_EQ(sent(), 0);

    t0 = now_ms();
    push_stop(200);                               /* and stopping does not wait for the server either */
    CHECK(now_ms() - t0 < 1500.0);
    CHECK_EQ(dropped(), 50);                      /* what was still queued counts as dropped: nothing vanishes */
    srv_stop();
}

/* A full queue must never make a batch vanish. Rule NothingVanishes. The model's queue holds 2. */
static void test_f2_full_queue_never_loses_a_batch_unseen(void)
{
    srv_start(0);
    srv.gate = 1;
    push_set_limits(5000, 30, 100, 2);
    start_sender();
    submit(1, 0);                                 /* 1. batch 1 is in the queue and being sent; the server is slow */
    CHECK(until_int(srv_got, 1, 2000));
    submit(2, 0);                                 /* 2. two more intervals end: batches 2 and 3 */
    submit(3, 0);                                 /*    the queue holds 2, so one must go */
    CHECK_EQ(dropped(), 1);                       /*    it is counted... */
    srv.gate = 0;                                 /* 3. the server answers batch 1 */
    CHECK(until_u64(sent, 2, 3000));

    CHECK_EQ(srv_took(), 2);
    CHECK_EQ(srv.took[0], 1);                     /* 4. batch 1 was the one being sent: it was not the one dropped */
    CHECK_EQ(srv.took[1], 3);                     /* 5. and what leaves the queue is the batch that was answered, */
    CHECK_EQ(srv_got(), 2);                       /*    so batch 3 is still there and is sent. Batch 2 was dropped and counted. */
    CHECK_EQ(sent() + dropped(), 3);              /* every batch is stored or counted as dropped */
    push_stop(500);
    srv_stop();
}

static void test_push_stop_ends_with_the_server_gone(void)   /* edge case: Ctrl+C while the server is away */
{
    srv_start(0);
    srv.gate = 1;                                 /* a server that takes the request and never answers */
    push_set_limits(2000, 1000, 10000, PUSH_QUEUE_MAX);
    start_sender();
    for (uint64_t i = 1; i <= 3; i++) submit(i, 0);
    CHECK(until_int(srv_got, 1, 2000));
    double t0 = now_ms();
    push_stop(2000);                              /* msgscope gives the queue 2 seconds */
    double took = now_ms() - t0;
    CHECK(took >= 1500.0 && took < 3000.0);
    CHECK_EQ(sent(), 0);
    CHECK_EQ(dropped(), 3);
    int port = srv.port;
    srv_stop();

    /* and with nothing listening at all */
    struct push_url u;
    char url[64], err[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d", port);
    CHECK_EQ(push_parse_url(url, &u, err, sizeof(err)), 0);
    CHECK_EQ(push_start(&u), 0);
    submit(1, 0);
    submit(2, 0);
    sleep_ms(100);
    t0 = now_ms();
    push_stop(300);
    CHECK(now_ms() - t0 < 1500.0);
    CHECK_EQ(dropped(), 2);
}

static void test_push_recovers_when_the_server_comes_back(void)   /* edge case: the server is not there when msgscope starts */
{
    srv_start(0);
    int port = srv.port;
    srv_stop();                                   /* nothing listens on this port now */

    struct push_url u;
    char url[64], err[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d", port);
    CHECK_EQ(push_parse_url(url, &u, err, sizeof(err)), 0);
    push_set_limits(500, 30, 100, PUSH_QUEUE_MAX);
    CHECK_EQ(push_start(&u), 0);
    for (uint64_t i = 1; i <= 3; i++) submit(i, 0);
    sleep_ms(300);
    CHECK_EQ(sent(), 0);
    CHECK(tries() >= 2);                          /* it keeps trying */
    CHECK_EQ(dropped(), 0);                       /* and keeps the batches meanwhile */

    srv_start(port);                              /* the server comes up */
    CHECK(until_u64(sent, 3, 3000));
    CHECK_EQ(srv_took(), 3);
    CHECK_EQ(srv.took[0], 1);
    CHECK_EQ(srv.took[2], 3);
    push_stop(500);
    srv_stop();
}

static atomic_int waiter_done;
static void *waiter(void *arg)
{
    (void)arg;
    submit(3, 1);                                 /* may wait: a replayed file has no live trace to fall behind */
    waiter_done = 1;
    return NULL;
}

static void test_push_replay_waits_for_room(void)   /* a replay must not drop its own batches */
{
    srv_start(0);
    srv.gate = 1;
    push_set_limits(5000, 30, 100, 2);
    start_sender();
    submit(1, 1);
    CHECK(until_int(srv_got, 1, 2000));
    submit(2, 1);                                 /* the queue of 2 is full now */
    waiter_done = 0;
    pthread_t th;
    pthread_create(&th, NULL, waiter, NULL);
    sleep_ms(150);
    CHECK_EQ(waiter_done, 0);                     /* the third submit waits for room... */
    CHECK_EQ(dropped(), 0);                       /* ...and nothing is dropped to make it */
    srv.gate = 0;
    pthread_join(th, NULL);
    CHECK_EQ(waiter_done, 1);
    CHECK(until_u64(sent, 3, 3000));
    CHECK_EQ(dropped(), 0);
    CHECK_EQ(srv.took[2], 3);
    push_stop(500);

    /* a waiting submit is let go when the sender is stopped */
    srv.gate = 1;
    srv.n_got = 0;
    start_sender();
    submit(1, 1);
    CHECK(until_int(srv_got, 1, 2000));
    submit(2, 1);
    waiter_done = 0;
    pthread_create(&th, NULL, waiter, NULL);
    sleep_ms(100);
    double t0 = now_ms();
    push_stop(200);
    pthread_join(th, NULL);
    CHECK(now_ms() - t0 < 1500.0);
    CHECK_EQ(waiter_done, 1);
    srv_stop();
}

/* Review finding: a replay reads its file in no time, so at its end the queue is full of its
 * own batches. They got 2 seconds in all, however the server was doing: with a server that
 * takes 150 ms a batch, most were dropped. Seen in the run with 500 played devices. */
static void test_replay_end_waits_while_the_server_answers(void)
{
    srv_start(0);
    srv.slow_ms = 150;
    push_set_limits(2000, 30, 100, 8);
    start_sender();
    for (uint64_t i = 1; i <= 6; i++) submit(i, 1);
    push_stop(300);                               /* msgscope ends: the wait is short, and six answers take 900 ms */
    CHECK_EQ(sent(), 6);
    CHECK_EQ(dropped(), 0);
    CHECK_EQ(srv_took(), 6);
    srv_stop();
}

/* Review finding: a replay that waited for room waited for ever when the server was gone.
 * The thread that waits is the one that would stop the sender, and Ctrl+C only set a flag
 * nobody looked at. */
static volatile sig_atomic_t ctrl_c;
static void test_replay_does_not_wait_for_a_server_that_is_gone(void)
{
    srv_start(0);
    int port = srv.port;
    srv_stop();                                   /* nothing listens on this port now */
    struct push_url u;
    char url[64], err[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d", port);
    CHECK_EQ(push_parse_url(url, &u, err, sizeof(err)), 0);

    /* no batch is taken for a while: the replay stops waiting, and drops as a live run does */
    push_set_limits(500, 30, 100, 2);
    push_set_patience(300);
    CHECK_EQ(push_start(&u), 0);
    double t0 = now_ms();
    for (uint64_t i = 1; i <= 5; i++) submit(i, 1);   /* this thread: before the fix it never came back from the third */
    double took = now_ms() - t0;
    CHECK(took >= 200.0 && took < 2000.0);        /* it did wait for room first */
    CHECK_EQ(dropped(), 3);
    push_stop(100);
    CHECK_EQ(sent(), 0);
    CHECK_EQ(dropped(), 5);

    /* Ctrl+C while it waits: at once */
    push_set_patience(0);                         /* the usual 10 seconds */
    ctrl_c = 0;
    push_watch(&ctrl_c);
    CHECK_EQ(push_start(&u), 0);
    submit(1, 1);
    submit(2, 1);
    waiter_done = 0;
    pthread_t th;
    pthread_create(&th, NULL, waiter, NULL);      /* submits batch 3, and waits */
    sleep_ms(200);
    CHECK_EQ(waiter_done, 0);
    t0 = now_ms();
    ctrl_c = 1;
    pthread_join(th, NULL);
    CHECK(now_ms() - t0 < 1000.0);
    CHECK_EQ(dropped(), 1);                       /* the oldest that waited made room */
    push_stop(100);
    CHECK_EQ(dropped(), 3);
    push_watch(NULL);
}

/* ---------------------------------------------------------------- tail mode */

static void test_tail_starts_from_an_answer(void)   /* the tail: asked -> running, when the device reads tail_s in an answer */
{
    srv_start(0);
    push_set_limits(2000, 50, 200, PUSH_QUEUE_MAX);
    CHECK_EQ(push_tail_on(), 0);                  /* no sender, no tail */
    start_sender();
    submit(1, 0);
    CHECK(until_u64(sent, 1, 3000));
    CHECK_EQ(push_tail_on(), 0);                  /* tail_s 0: nobody asked */

    srv.tail_s = 60;                              /* someone clicks "Live tail" */
    srv.error_first = 1;                          /* the first answer after that is no good... */
    submit(2, 0);
    CHECK(until_u64(sent, 2, 3000));              /* ...the batch is sent again, and that answer says it too */
    CHECK_EQ(push_tail_on(), 1);
    push_stop(500);
    CHECK_EQ(push_tail_on(), 0);                  /* a stopped sender tails nothing */

    srv.tail_s = 0;
    start_sender();                               /* and a new one does not take the old tail over */
    CHECK_EQ(push_tail_on(), 0);
    push_stop(500);
    srv_stop();
}

static void test_tail_ends_by_itself(void)       /* edge case: the server goes away during a tail */
{
    srv_start(0);
    srv.tail_s = 1;
    push_set_limits(300, 50, 200, PUSH_QUEUE_MAX);
    start_sender();
    submit(1, 0);
    CHECK(until_u64(sent, 1, 3000));
    CHECK_EQ(push_tail_on(), 1);
    srv_stop();                                   /* no answer will ever say "stop" */
    submit(2, 0);
    sleep_ms(500);
    CHECK_EQ(push_tail_on(), 1);                  /* still inside its second */
    sleep_ms(800);
    CHECK_EQ(push_tail_on(), 0);                  /* the device's own deadline has passed: it needs no word from the server */
    CHECK_EQ(sent(), 1);
    push_stop(200);
}

static void test_tail_is_extended_by_a_later_answer(void)   /* the tail: running -> running, and the server can end it */
{
    srv_start(0);
    srv.tail_s = 1;
    push_set_limits(2000, 50, 200, PUSH_QUEUE_MAX);
    start_sender();
    submit(1, 0);
    CHECK(until_u64(sent, 1, 3000));
    sleep_ms(600);
    submit(2, 0);                                 /* 0.6 s in: this answer carries one more second */
    CHECK(until_u64(sent, 2, 3000));
    sleep_ms(650);
    CHECK_EQ(push_tail_on(), 1);                  /* 1.25 s after the first answer: the deadline has moved */

    srv.tail_s = 9999;                            /* a server gone wrong cannot make a device tail for hours */
    submit(3, 0);
    CHECK(until_u64(sent, 3, 3000));
    CHECK(push_tail_left_ms() <= 300 * 1000);
    CHECK(push_tail_left_ms() > 290 * 1000);

    srv.tail_s = 0;                               /* the tail's time is up on the server: its answer says so */
    submit(4, 0);
    CHECK(until_u64(sent, 4, 3000));
    CHECK_EQ(push_tail_on(), 0);                  /* the device stops with that answer */
    CHECK_EQ(push_tail_left_ms(), 0);
    push_stop(500);
    srv_stop();
}

static void hang(int sig) { (void)sig; printf("FAIL: a test hung for 60 seconds\n"); _exit(1); }

int main(void)
{
    signal(SIGALRM, hang);
    alarm(60);

    RUN(test_push_parse_url);
    RUN(test_push_device_name);
    RUN(test_push_delivers_in_order);
    RUN(test_push_retries_after_no_answer);
    RUN(test_push_drops_on_400);
    RUN(test_push_submit_never_waits);
    RUN(test_f2_full_queue_never_loses_a_batch_unseen);
    RUN(test_push_stop_ends_with_the_server_gone);
    RUN(test_push_recovers_when_the_server_comes_back);
    RUN(test_push_replay_waits_for_room);
    RUN(test_replay_end_waits_while_the_server_answers);
    RUN(test_replay_does_not_wait_for_a_server_that_is_gone);
    RUN(test_tail_starts_from_an_answer);
    RUN(test_tail_ends_by_itself);
    RUN(test_tail_is_extended_by_a_later_answer);
    return T_DONE("test_push");
}
