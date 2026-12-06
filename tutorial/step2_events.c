/*
 * step2_events: step 2 of docs/tutorial-live-trace.md.
 *
 * Decodes the records of the stream into events and prints the four message
 * events: SND_MESSAGE, REC_MESSAGE, REPLY_MESSAGE and MSG_ERROR. They are
 * printed in the order they arrive, which is not time order.
 *
 *   step2_events [NAME] [SECONDS]
 *
 * NAME     only events that name a program whose name contains NAME
 * SECONDS  stop after this many seconds. Without it: until Ctrl+C.
 *
 * Run it as root on a QNX 8.0 target. Build:
 *   qcc -Vgcc_ntox86_64 -Wall -o step2_events step2_events.c
 */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/trace.h>
#include <sys/wait.h>

#define MAX_CPUS   64
#define MAX_WORDS  20            /* data words kept per event: enough for a 72-byte name */

/* ---------------------------------------------- 1. tracelogger on a pipe */

static pid_t logger;
static int   fd = -1;

static void start_tracelogger(void)
{
    int p[2];
    if (pipe(p) == -1) { perror("pipe"); exit(1); }
    logger = fork();
    if (logger == -1) { perror("fork"); exit(1); }
    if (logger == 0) {
        dup2(p[1], STDOUT_FILENO);          /* tracelogger's output is the pipe */
        close(p[0]);
        close(p[1]);
        execlp("tracelogger", "tracelogger", "-c", "-w", "-D", "1", "-F1", "-F2", "-F7", "-f", "-", (char *)NULL);
        perror("tracelogger");
        _exit(127);
    }
    close(p[1]);                            /* only tracelogger writes: when it stops, our read ends */
    fd = p[0];
}

static void stop_tracelogger(void)
{
    kill(logger, SIGTERM);
    waitpid(logger, NULL, 0);
}

static void die(const char *why)
{
    fprintf(stderr, "%s\n", why);
    stop_tracelogger();
    exit(1);
}

/* ---------------------------------------------- 2. the bytes of the stream */

static unsigned char buf[65536];
static size_t        have, pos;

/* The next n bytes of the stream, or NULL when it has ended. */
static const unsigned char *take(size_t n)
{
    while (have - pos < n) {
        memmove(buf, buf + pos, have - pos);
        have -= pos;
        pos = 0;
        ssize_t r = read(fd, buf + have, sizeof(buf) - have);
        if (r <= 0) return NULL;
        have += (size_t)r;
    }
    pos += n;
    return buf + pos - n;
}

static char     header[4096];
static uint64_t cycles_per_sec;

/* The number after TRACE_<key>:: in the text header. */
static uint64_t header_number(const char *key)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "TRACE_%s::", key);
    const char *p = strstr(header, pat);
    return p != NULL ? strtoull(p + strlen(pat), NULL, 10) : 0;
}

static void read_header(void)
{
    static const char END[] = "TRACE_HEADER_END::";
    const size_t         e = sizeof(END) - 1;
    const unsigned char *b = NULL;
    size_t               n = 0;

    while (n < sizeof(header) - 1 && (b = take(1)) != NULL) {
        header[n++] = (char)*b;
        if (n >= e && memcmp(header + n - e, END, e) == 0) break;
    }
    header[n] = '\0';
    if (b == NULL || strncmp(header, "TRACE_HEADER_BEGIN::", 20) != 0)
        die("no trace stream. Are you root? Is another tracelogger running?");

    cycles_per_sec = header_number("CYCLES_PER_SEC");
    if (cycles_per_sec == 0) die("the trace header is not one this program knows");
    for (uint64_t skip = header_number("SYSPAGE_LEN"); skip > 0; skip--)    /* the system page: binary, not needed */
        if (take(1) == NULL) die("the stream ended in the system page");
}

/* ---------------------------------------------- 3. records into events */

struct event {
    uint64_t t;                  /* the full time, in CPU cycles */
    uint32_t ts;                 /* the low half of the time, as logged */
    int      cpu;
    unsigned cls, ev;            /* class and event number, from the header word */
    int      n;                  /* data words in w */
    uint32_t w[MAX_WORDS];
};

static struct {
    uint32_t     msb, lsb;       /* the time: the high half from the TIME event, the last low half seen */
    int          timed;
    struct event part;           /* an event in parts, being put together */
    int          joining;
} cpu[MAX_CPUS];

static uint64_t    first, newest;
static const char *want = "";

static uint32_t word(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---------------------------------------------- 4. names, and the message events */

static struct { int pid; char name[32]; } procs[512];
static int nprocs;

static void set_name(int pid, const char *path, size_t max)
{
    char full[MAX_WORDS * 4 + 1];
    if (max > sizeof(full) - 1) max = sizeof(full) - 1;
    memcpy(full, path, max);
    full[max] = '\0';
    const char *base = strrchr(full, '/');                       /* "./demo_server" -> "demo_server" */
    base = base != NULL ? base + 1 : full;

    int i = 0;
    while (i < nprocs && procs[i].pid != pid) i++;
    if (i == nprocs) {
        if (nprocs == (int)(sizeof(procs) / sizeof(procs[0]))) return;
        nprocs++;
    }
    procs[i].pid = pid;
    snprintf(procs[i].name, sizeof(procs[i].name), "%.31s", base);
}

static void label(char *out, size_t max, int pid)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].pid == pid) { snprintf(out, max, "%s", procs[i].name); return; }
    snprintf(out, max, "pid %d", pid);
}

static void handle(const struct event *e)
{
    char   who[48];
    double sec = (double)e->t / (double)cycles_per_sec;          /* seconds since the target booted */

    if (e->cls == _TRACE_PR_TH_C) {
        if (e->ev == _TRACE_PR_TH_CREATE_P_NAME && e->n > 2)     /* ppid, pid, the name */
            set_name((int)e->w[1], (const char *)(e->w + 2), (size_t)(e->n - 2) * 4);
        return;
    }
    if (e->cls != _TRACE_COMM_C) return;

    label(who, sizeof(who), (int)e->w[1]);
    if (strstr(who, want) == NULL) return;
    switch (e->ev) {
    case _NTO_TRACE_COMM_SMSG:                                   /* rcvid, pid of the server */
        printf("%12.6f  cpu %d  SND_MESSAGE    to %s, rcvid 0x%x\n", sec, e->cpu, who, (unsigned)e->w[0]);
        break;
    case _NTO_TRACE_COMM_RMSG:                                   /* rcvid, pid of the server */
        printf("%12.6f  cpu %d  REC_MESSAGE    by %s, rcvid 0x%x\n", sec, e->cpu, who, (unsigned)e->w[0]);
        break;
    case _NTO_TRACE_COMM_REPLY:                                  /* tid, pid of the client */
        printf("%12.6f  cpu %d  REPLY_MESSAGE  to %s, thread %u\n", sec, e->cpu, who, (unsigned)e->w[0]);
        break;
    case _NTO_TRACE_COMM_ERROR:                                  /* tid, pid of the client */
        printf("%12.6f  cpu %d  MSG_ERROR      to %s, thread %u\n", sec, e->cpu, who, (unsigned)e->w[0]);
        break;
    }
}

/* A whole event of CPU c: give it its full time and hand it on. */
static void whole(int c, struct event *e)
{
    if (e->cls == _TRACE_CONTROL_C && e->ev == _TRACE_CONTROL_TIME) {
        cpu[c].msb = e->w[0];               /* opens every buffer: the high and the low half of the time */
        cpu[c].lsb = e->w[1];
        cpu[c].timed = 1;
        return;
    }
    if (!cpu[c].timed) return;
    if (e->ts < cpu[c].lsb && cpu[c].lsb - e->ts > 0x80000000u) cpu[c].msb++;    /* the low half wrapped */
    cpu[c].lsb = e->ts;
    e->t = (uint64_t)cpu[c].msb << 32 | e->ts;

    if (first == 0) first = e->t;
    if (e->t > newest) newest = e->t;
    handle(e);
}

/* One 16-byte record: a whole event, or one part of a longer one. */
static void record(const unsigned char *r)
{
    uint32_t      h = word(r), s = _TRACE_GET_STRUCT(h);
    int           c = (int)_NTO_TRACE_GETCPU(h);
    struct event *e = &cpu[c].part;

    if (s == _TRACE_STRUCT_S || s == _TRACE_STRUCT_CB) {         /* whole, or the first part */
        e->cls = _NTO_TRACE_GETEVENT_C(h);
        e->ev = _NTO_TRACE_GETEVENT(h);
        e->ts = word(r + 4);
        e->cpu = c;
        e->n = 0;
        cpu[c].joining = 1;
    } else if (!cpu[c].joining) {
        return;                                                  /* a part with no start */
    }
    if (e->n + 2 <= MAX_WORDS) {
        e->w[e->n++] = word(r + 8);
        e->w[e->n++] = word(r + 12);
    }
    if (s == _TRACE_STRUCT_S || s == _TRACE_STRUCT_CE) {         /* whole, or the last part */
        cpu[c].joining = 0;
        whole(c, e);
    }
}

int main(int argc, char **argv)
{
    uint64_t secs = argc > 2 ? strtoull(argv[2], NULL, 10) : 0;
    if (argc > 1) want = argv[1];
    static char out[1 << 16];
    setvbuf(stdout, out, _IOFBF, sizeof(out));       /* see the fflush() below */

    start_tracelogger();
    read_header();

    const unsigned char *r;
    while ((r = take(16)) != NULL) {
        record(r);
        /* Nothing more is waiting: one write() for the whole batch. Each write() is a
         * message too, and is traced: line by line, the tracer would feed itself. */
        if (have - pos < 16) fflush(stdout);
        if (secs > 0 && newest - first > secs * cycles_per_sec) break;
    }
    stop_tracelogger();
    return 0;
}
