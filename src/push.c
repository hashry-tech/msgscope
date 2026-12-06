/* push: see push.h. */
#include "push.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#define SLICE_MS 50                      /* how often a wait looks whether msgscope is stopping */

static int op_timeout_ms  = 2000;        /* connect, send and receive: each may take this long */
static int first_retry_ms = 1000;        /* after a failed try: wait this long, then twice as long, ... */
static int max_retry_ms   = 10000;       /* ... up to this */
static int queue_max      = PUSH_QUEUE_MAX;

struct item {
    char    *text;
    size_t   len;
    uint64_t seq;
    int      flying;                     /* it is being sent right now */
};

static pthread_mutex_t    mu = PTHREAD_MUTEX_INITIALIZER;   /* guards everything below */
static pthread_cond_t     wake = PTHREAD_COND_INITIALIZER;  /* for the sender: there is work, or a stop */
static pthread_cond_t     moved = PTHREAD_COND_INITIALIZER; /* for the others: the queue got shorter, or the sender ended */
static struct item        q[PUSH_QUEUE_MAX];                /* oldest first */
static int                qn;
static struct push_url    url;
static pthread_t          thread;
static int                started, stopping, ended;
static double             stop_at;                          /* when the sender must be gone, on the clock of now_ms() */
static struct push_counts counts;
static double             tail_until;                       /* the device tails until then, on the clock of now_ms(). 0: no tail */

/* A replayed file is patient: it waits for room in the queue, and at its end for the queue
 * to empty. But only while the server takes batches, and not after Ctrl+C. */
static int                patient;                          /* a batch came in with may_wait: this run replays a file */
static int                patience_ms = 10000;              /* with no batch delivered for this long, a replay stops waiting */
static double             last_progress;                    /* when the server last answered a batch, on the clock of now_ms() */
static int                stop_wait_ms;                     /* what push_stop() was given */
static const volatile sig_atomic_t *give_up;                /* set by a signal handler: msgscope was asked to stop */

static int asked_to_give_up(void) { return give_up != NULL && *give_up; }

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Waits on a condition for at most ms. The lock is held. */
static void wait_ms(pthread_cond_t *c, int ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(c, &mu, &until);
}

/* ---------------------------------------------------------------- the URL and the names */

static int bad(char *err, size_t errmax, const char *what)
{
    snprintf(err, errmax, "%s", what);
    return -1;
}

int push_parse_url(const char *text, struct push_url *out, char *err, size_t errmax)
{
    memset(out, 0, sizeof(*out));
    if (errmax > 0) err[0] = '\0';

    if (strncmp(text, "https://", 8) == 0)
        return bad(err, errmax, "--push cannot use https yet: this version speaks plain http:// only");
    if (strncmp(text, "http://", 7) != 0)
        return bad(err, errmax, "--push needs a URL like http://192.168.1.10:8080");
    const char *p = text + 7;

    size_t hl = strcspn(p, ":/");
    if (hl == 0) return bad(err, errmax, "--push: the URL has no host");
    if (hl >= sizeof(out->host)) return bad(err, errmax, "--push: the host name is too long");
    for (size_t i = 0; i < hl; i++)
        if ((unsigned char)p[i] <= ' ' || (unsigned char)p[i] >= 0x7f) return bad(err, errmax, "--push: the host name has a character that cannot be in one");
    memcpy(out->host, p, hl);
    p += hl;

    snprintf(out->port, sizeof(out->port), "80");
    if (*p == ':') {
        p++;
        size_t pl = strspn(p, "0123456789");
        long   port = pl > 0 && pl <= 5 ? strtol(p, NULL, 10) : 0;
        if (port < 1 || port > 65535 || (p[pl] != '\0' && p[pl] != '/'))
            return bad(err, errmax, "--push: the port must be a number from 1 to 65535");
        snprintf(out->port, sizeof(out->port), "%ld", port);
        p += pl;
    }

    if (*p == '\0' || strcmp(p, "/") == 0) {
        snprintf(out->path, sizeof(out->path), "/ingest");
    } else {
        if (strlen(p) >= sizeof(out->path)) return bad(err, errmax, "--push: the path is too long");
        for (const char *c = p; *c != '\0'; c++)
            if ((unsigned char)*c <= ' ' || (unsigned char)*c >= 0x7f) return bad(err, errmax, "--push: the path has a character that cannot be in one");
        snprintf(out->path, sizeof(out->path), "%s", p);
    }
    return 0;
}

void push_device_name(const char *flag, char *out, size_t max)
{
    char host[256] = "";
    if (flag == NULL || flag[0] == '\0') {
        if (gethostname(host, sizeof(host) - 1) != 0) host[0] = '\0';
        host[sizeof(host) - 1] = '\0';
        flag = host[0] != '\0' ? host : "unknown";
    }
    snprintf(out, max, "%.64s", flag);
}

void push_run_id(char *out, size_t max)
{
    static char id[32];
    if (id[0] == '\0') {                 /* made once: the same for the whole run */
        /* The clock and the process id are not enough. A device with no clock chip starts at
         * the same time on every boot, and a boot script gives msgscope the same process id.
         * The server would take the batches of the second boot for repeats of the first. So
         * a third part: the time since boot to the nanosecond, and random bytes where there are any. */
        struct timespec ts = { 0, 0 };
        clock_gettime(CLOCK_MONOTONIC, &ts);
        unsigned long third = (unsigned long)ts.tv_nsec ^ ((unsigned long)ts.tv_sec << 20);
        FILE *f = fopen("/dev/urandom", "rb");
        if (f != NULL) {
            unsigned long r = 0;
            if (fread(&r, sizeof(r), 1, f) == 1) third ^= r;
            fclose(f);
        }
        snprintf(id, sizeof(id), "%08lx-%08lx-%08lx", (unsigned long)time(NULL) & 0xffffffffUL,
                 (unsigned long)getpid() & 0xffffffffUL, third & 0xffffffffUL);
    }
    snprintf(out, max, "%s", id);
}

/* ---------------------------------------------------------------- one request */

/* Must the sender give up right now? Called from the sender thread with the lock not held. */
static int out_of_time(void)
{
    pthread_mutex_lock(&mu);
    int out = stopping && now_ms() >= stop_at;
    pthread_mutex_unlock(&mu);
    return out;
}

/* How long one step of a request may take. */
static int op_timeout(void)
{
    pthread_mutex_lock(&mu);
    int ms = op_timeout_ms;
    pthread_mutex_unlock(&mu);
    return ms;
}

/* Waits until fd is ready for `events`, for at most the time one step may take.
 * It looks every SLICE_MS whether msgscope is stopping. 1 when ready. */
static int ready(int fd, short events)
{
    for (double end = now_ms() + op_timeout(); now_ms() < end; ) {
        if (out_of_time()) return 0;
        struct pollfd p = { fd, events, 0 };
        int r = poll(&p, 1, SLICE_MS);
        if (r == 1) return 1;
        if (r == -1 && errno != EINTR) return 0;
    }
    return 0;
}

/* Sends one batch. Returns the HTTP status of the answer, or -1 when there was none.
 * *tail_s gets the answer's tail_s, or -1 when the answer has none. */
static int post(const char *body, size_t len, int *tail_s)
{
    *tail_s = -1;
    /* An address like 192.168.122.1 is used as it is. Only a name is looked up, and on every
     * try, since what it points to may change. A lookup reads files and makes message calls
     * of its own, which the trace then shows: an address costs none of that. */
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((unsigned short)atoi(url.port));
    if (inet_pton(AF_INET, url.host, &to.sin_addr) != 1) {
        struct addrinfo hints, *ai = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(url.host, url.port, &hints, &ai) != 0 || ai == NULL) return -1;
        if (ai->ai_addrlen != sizeof(to)) { freeaddrinfo(ai); return -1; }
        memcpy(&to, ai->ai_addr, sizeof(to));
        freeaddrinfo(ai);
    }

    int code = -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);     /* no step may block: every wait goes through ready() */

    int rc = connect(fd, (struct sockaddr *)&to, sizeof(to));
    if (rc == -1 && errno != EINPROGRESS) goto out;
    if (rc == -1) {
        int       e = 0;
        socklen_t el = sizeof(e);
        if (!ready(fd, POLLOUT)) goto out;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0 || e != 0) goto out;
    }

    char head[512];
    int  hl = snprintf(head, sizeof(head),
                       "POST %s HTTP/1.1\r\nHost: %s:%s\r\nContent-Type: application/x-ndjson\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                       url.path, url.host, url.port, len);
    const char *part[2] = { head, body };
    size_t      size[2] = { (size_t)hl, len };
    for (int i = 0; i < 2; i++) {
        for (size_t off = 0; off < size[i]; ) {
            ssize_t w = send(fd, part[i] + off, size[i] - off, MSG_NOSIGNAL);
            if (w > 0) { off += (size_t)w; continue; }
            if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (!ready(fd, POLLOUT)) goto out;
                continue;
            }
            goto out;
        }
    }

    /* The answer: the status in "HTTP/1.1 200 ...", and tail_s from the small JSON body.
     * What does not fit is read and thrown away until the server closes, so that it sees
     * a clean end. */
    char   ans[1024];
    size_t got = 0;
    for (;;) {
        if (!ready(fd, POLLIN)) break;
        ssize_t r = recv(fd, ans + got, sizeof(ans) - 1 - got, 0);
        if (r == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (r <= 0) break;                                   /* closed, or broken */
        got += (size_t)r;
        if (got >= sizeof(ans) - 1) got = sizeof(ans) / 2;   /* keep the start, overwrite the rest */
    }
    ans[got < sizeof(ans) ? got : sizeof(ans) - 1] = '\0';
    if (strncmp(ans, "HTTP/1.", 7) == 0 && strlen(ans) >= 12) {
        int c = atoi(ans + 9);
        if (c >= 100 && c <= 599) code = c;
    }
    const char *json = strstr(ans, "\r\n\r\n");              /* the body comes after the empty line */
    const char *key = json != NULL ? strstr(json, "\"tail_s\":") : NULL;
    if (key != NULL) {
        key += 9;
        while (*key == ' ') key++;
        if (*key >= '0' && *key <= '9') {
            long s = strtol(key, NULL, 10);
            *tail_s = s > PUSH_TAIL_MAX_S ? PUSH_TAIL_MAX_S : (int)s;   /* a server gone wrong cannot make a device tail for hours */
        }
    }
out:
    close(fd);
    return code;
}

/* ---------------------------------------------------------------- the queue and the sender thread */

static void take_out(int i)              /* frees item i and closes the gap */
{
    free(q[i].text);
    memmove(&q[i], &q[i + 1], (size_t)(qn - i - 1) * sizeof(q[0]));
    qn--;
}

static int find(uint64_t seq)
{
    for (int i = 0; i < qn; i++)
        if (q[i].seq == seq) return i;
    return -1;
}

static void *loop(void *arg)
{
    (void)arg;
    int    retry_ms = 0;
    double not_before = 0;

    pthread_mutex_lock(&mu);
    for (;;) {
        double now = now_ms();
        if (stopping && (qn == 0 || now >= stop_at)) break;
        if (qn == 0 || now < not_before) {                   /* nothing to do yet: wait for work, the retry time, or a stop */
            int ms = qn == 0 ? 200 : (int)(not_before - now) + 1;
            if (stopping && stop_at - now < ms) ms = (int)(stop_at - now) + 1;
            wait_ms(&wake, ms < 1 ? 1 : ms > 200 ? 200 : ms);
            continue;
        }

        q[0].flying = 1;                                     /* the oldest batch goes first */
        uint64_t    seq = q[0].seq;
        const char *text = q[0].text;                        /* stays ours: a batch that is being sent is never dropped */
        size_t      len = q[0].len;
        counts.tries++;
        pthread_mutex_unlock(&mu);
        int tail_s = -1;
        int code = post(text, len, &tail_s);
        pthread_mutex_lock(&mu);

        int i = find(seq);                                   /* by its number, not "the first in the queue" */
        if (code >= 200 && code < 300) {
            /* Every answer says how long to tail from now. More time moves the deadline, 0 ends
             * the tail. With no answer the deadline stays, and passes by itself. */
            if (tail_s >= 0) tail_until = tail_s > 0 ? now_ms() + tail_s * 1000.0 : 0;
            if (i >= 0) take_out(i);
            counts.sent++;
            retry_ms = 0;
            not_before = 0;
            last_progress = now_ms();
            /* At the end of a replay the queue is full of its own batches. While the server
             * takes them, the time to empty it starts again with each one. */
            if (stopping && patient && !asked_to_give_up()) stop_at = last_progress + stop_wait_ms;
        } else if (code >= 400 && code < 500) {              /* the server will never take this one */
            if (i >= 0) take_out(i);
            counts.dropped++;
            retry_ms = 0;
            not_before = 0;
            last_progress = now_ms();                        /* it answered: it is there */
        } else {                                             /* no answer, or the server is in trouble: again, later */
            if (i >= 0) q[i].flying = 0;
            retry_ms = retry_ms == 0 ? first_retry_ms : retry_ms * 2 > max_retry_ms ? max_retry_ms : retry_ms * 2;
            not_before = now_ms() + retry_ms;
        }
        pthread_cond_broadcast(&moved);
    }
    counts.dropped += (uint64_t)qn;                          /* what could not be sent in time is counted, not forgotten */
    while (qn > 0) take_out(qn - 1);
    ended = 1;
    pthread_cond_broadcast(&moved);
    pthread_mutex_unlock(&mu);
    return NULL;
}

int push_start(const struct push_url *u)
{
    pthread_mutex_lock(&mu);
    if (started) { pthread_mutex_unlock(&mu); return -1; }
    url = *u;
    qn = 0;
    stopping = ended = 0;
    tail_until = 0;
    patient = 0;
    last_progress = now_ms();
    memset(&counts, 0, sizeof(counts));
    if (pthread_create(&thread, NULL, loop, NULL) != 0) { pthread_mutex_unlock(&mu); return -1; }
    started = 1;
    pthread_mutex_unlock(&mu);
    return 0;
}

void push_submit(char *text, size_t len, uint64_t seq, int may_wait)
{
    pthread_mutex_lock(&mu);
    if (may_wait) patient = 1;
    while (started && !stopping && qn >= queue_max) {
        /* A replay waits for room. Not for ever: the thread that waits here is the one that
         * would call push_stop(), so nothing else could end the wait. It ends on Ctrl+C, and
         * when the server has taken no batch for a while. From then on a replay drops as a
         * live run does. */
        if (may_wait && !asked_to_give_up() && now_ms() - last_progress < patience_ms) {
            wait_ms(&moved, 100);
            continue;
        }
        int oldest = q[0].flying ? 1 : 0;                    /* the oldest one that WAITS: never the one being sent */
        if (oldest >= qn) break;                             /* a queue of one, and it is being sent: the new batch goes instead */
        take_out(oldest);
        counts.dropped++;
    }
    if (!started || stopping || qn >= queue_max) {
        free(text);
        counts.dropped++;
    } else {
        q[qn++] = (struct item){ text, len, seq, 0 };
        pthread_cond_signal(&wake);
    }
    pthread_mutex_unlock(&mu);
}

void push_stop(int wait)
{
    pthread_mutex_lock(&mu);
    if (!started) { pthread_mutex_unlock(&mu); return; }
    stop_wait_ms = wait > 0 ? wait : 0;
    stop_at = now_ms() + stop_wait_ms;
    stopping = 1;
    pthread_cond_broadcast(&wake);
    pthread_cond_broadcast(&moved);                          /* a submit that waits for room is let go */

    /* The sender looks at the clock every SLICE_MS, so it is gone soon after
     * stop_at. One thing can hold it longer: a name lookup that hangs. Then
     * it is left behind instead of waited for. */
    while (!ended && now_ms() < stop_at + 1000) wait_ms(&moved, SLICE_MS);
    int gone = ended;
    if (!gone) counts.dropped += (uint64_t)qn;               /* left behind with its queue: those batches are lost, so they are counted */
    started = 0;
    pthread_mutex_unlock(&mu);
    if (gone) pthread_join(thread, NULL);
    else      pthread_detach(thread);
}

long push_tail_left_ms(void)
{
    pthread_mutex_lock(&mu);
    double left = started && tail_until > 0 ? tail_until - now_ms() : 0;
    pthread_mutex_unlock(&mu);
    return left > 0 ? (long)left + 1 : 0;
}

int push_tail_on(void)
{
    return push_tail_left_ms() > 0;
}

void push_get_counts(struct push_counts *out)
{
    pthread_mutex_lock(&mu);
    *out = counts;
    pthread_mutex_unlock(&mu);
}

void push_watch(const volatile sig_atomic_t *flag)
{
    pthread_mutex_lock(&mu);
    give_up = flag;
    pthread_mutex_unlock(&mu);
}

void push_set_patience(int ms)
{
    pthread_mutex_lock(&mu);
    patience_ms = ms > 0 ? ms : 10000;
    pthread_mutex_unlock(&mu);
}

void push_set_limits(int op, int first_retry, int max_retry, int queue)
{
    pthread_mutex_lock(&mu);
    if (op > 0) op_timeout_ms = op;
    if (first_retry > 0) first_retry_ms = first_retry;
    if (max_retry > 0) max_retry_ms = max_retry;
    if (queue > 0) queue_max = queue > PUSH_QUEUE_MAX ? PUSH_QUEUE_MAX : queue;
    pthread_mutex_unlock(&mu);
}
