/*
 * step4_types: the finished tracer of docs/tutorial-live-trace.md.
 *
 * One line per finished call: who called whom, the type of the message, how
 * long the client waited, how long the server took, and what MsgSend()
 * returned.
 *
 *   step4_types [NAME] [SECONDS]
 *
 * NAME     only calls where a program's name contains NAME
 * SECONDS  stop after this many seconds. Without it: until Ctrl+C.
 *
 * New in this step: TraceEvent() adds the entry and the exit of the two send
 * kernel calls to the running trace. The entry holds the message type, the
 * exit holds the result and is the real end of the call.
 *
 * Run it as root on a QNX 8.0 target. Build:
 *   qcc -Vgcc_ntox86_64 -Wall -o step4_types step4_types.c
 */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/iomsg.h>
#include <sys/kercalls.h>
#include <sys/neutrino.h>
#include <sys/states.h>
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
static int      cpus;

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
    cpus = (int)header_number("CPU_NUM");
    if (cycles_per_sec == 0 || cpus < 1 || cpus > MAX_CPUS) die("the trace header is not one this program knows");
    for (uint64_t skip = header_number("SYSPAGE_LEN"); skip > 0; skip--)    /* the system page: binary, not needed */
        if (take(1) == NULL) die("the stream ended in the system page");
}

/* ---------------------------------------------- 3. records into events */

struct event {
    uint64_t t;                  /* the full time, in CPU cycles */
    uint64_t seq;                /* the order of arrival */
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
    uint64_t     last;           /* time of this CPU's newest event */
    int          pid, tid;       /* the thread running on this CPU */
} cpu[MAX_CPUS];

static struct event *pend;       /* events not handed on yet */
static size_t        npend, pend_cap;
static uint64_t      first, newest, arrived;

static uint32_t word(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* A whole event of CPU c: give it its full time and put it in the queue. */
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
    e->seq = arrived++;

    if (first == 0) {
        first = e->t;
        for (int o = 0; o < cpus; o++) cpu[o].last = e->t;      /* every CPU is waited for from now */
    }
    cpu[c].last = e->t;
    if (e->t > newest) newest = e->t;

    if (npend == pend_cap) {
        pend_cap = pend_cap ? pend_cap * 2 : 4096;
        pend = realloc(pend, pend_cap * sizeof(*pend));
        if (pend == NULL) die("out of memory");
    }
    pend[npend++] = *e;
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

/* ---------------------------------------------- 4. events into calls */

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

struct call {
    int      pid, tid;           /* the client thread. pid 0: the slot is free. */
    int      server;             /* pid of the server; 0 until the message is sent */
    uint32_t rcvid;
    unsigned type;               /* the first 16 bits of the message */
    uint64_t t_send, t_recv, t_reply;
};
static struct call calls[1024];
static const char *want = "";

/* The open call of a client thread. With make, a free slot when there is none. */
static struct call *call_of(int pid, int tid, int make)
{
    struct call *spare = NULL;
    for (struct call *k = calls; k < calls + sizeof(calls) / sizeof(calls[0]); k++) {
        if (k->pid == pid && k->tid == tid) return k;
        if (k->pid == 0 && spare == NULL) spare = k;
    }
    if (!make || spare == NULL || pid == 0) return NULL;
    memset(spare, 0, sizeof(*spare));
    spare->pid = pid;
    spare->tid = tid;
    return spare;
}

static const char *type_name(unsigned type)
{
    static char hex[16];
    switch (type) {
    case _IO_CONNECT: return "connect";
    case _IO_READ:    return "read";
    case _IO_WRITE:   return "write";
    case _IO_STAT:    return "stat";
    case _IO_DEVCTL:  return "devctl";
    case _IO_LSEEK:   return "lseek";
    case _IO_MSG:     return "msg";
    case _IO_CLOSE:   return "close";
    }
    snprintf(hex, sizeof(hex), "0x%x", type);
    return hex;
}

static void span(char *out, size_t max, uint64_t from, uint64_t to)
{
    if (from == 0 || to == 0) snprintf(out, max, "-");
    else snprintf(out, max, "%.3f", (double)(to - from) * 1000.0 / (double)cycles_per_sec);
}

static void print_call(const struct call *k, uint64_t t_end, int err)
{
    char client[48], server[48], who[64], wait[24], service[24], total[24];
    label(client, sizeof(client), k->pid);
    label(server, sizeof(server), k->server);
    if (strstr(client, want) == NULL && strstr(server, want) == NULL) return;
    snprintf(who, sizeof(who), "%s/%d", client, k->tid);
    span(wait, sizeof(wait), k->t_send, k->t_recv);
    span(service, sizeof(service), k->t_recv, k->t_reply);
    span(total, sizeof(total), k->t_send, t_end);
    printf("%-20s %-20s %-8s %9s %9s %9s  %s\n", who, server, type_name(k->type), wait, service, total,
           err == 0 ? "ok" : strerror(err));
}

static void handle(const struct event *e)
{
    int          c = e->cpu;
    struct call *k;

    if (e->cls == _TRACE_PR_TH_C) {
        if (e->ev == STATE_RUNNING) {                            /* pid, tid: this thread runs on this CPU now */
            cpu[c].pid = (int)e->w[0];
            cpu[c].tid = (int)e->w[1];
        } else if (e->ev == _TRACE_PR_TH_CREATE_P_NAME && e->n > 2) {    /* ppid, pid, the name */
            set_name((int)e->w[1], (const char *)(e->w + 2), (size_t)(e->n - 2) * 4);
        }
        return;
    }

    if (e->cls == _TRACE_KER_CALL_C) {
        unsigned kercall = e->ev & _NTO_TRACE_KERCALLMASK;
        if (kercall != __KER_MSG_SENDV && kercall != __KER_MSG_SENDVNC) return;
        if (!(e->ev & _TRACE_MAX_KER_CALL_NUM)) {
            /* Entry, by the thread running here: the connection id, the part counts, then
             * the first 12 bytes of the message. Word 5 starts the message: its type. */
            if (e->n < 6 || (k = call_of(cpu[c].pid, cpu[c].tid, 1)) == NULL) return;
            k->server = 0;
            k->t_send = k->t_recv = k->t_reply = 0;
            k->type = e->w[5] & 0xffffu;
        } else {
            /* Exit: the call is over. The 64-bit form says it worked. The short form
             * holds -1 and the error number. */
            if ((k = call_of(cpu[c].pid, cpu[c].tid, 0)) == NULL) return;
            if (k->t_send != 0) print_call(k, e->t, (e->ev & _NTO_TRACE_KERCALL64) ? 0 : (int)e->w[1]);
            k->pid = 0;
        }
        return;
    }

    if (e->cls != _TRACE_COMM_C) return;
    switch (e->ev) {
    case _NTO_TRACE_COMM_SMSG:                                   /* rcvid, pid of the server */
        if ((k = call_of(cpu[c].pid, cpu[c].tid, 0)) == NULL) return;    /* no entry seen: it began before we did */
        k->rcvid = e->w[0];
        k->server = (int)e->w[1];
        k->t_send = e->t;
        break;
    case _NTO_TRACE_COMM_RMSG:                                   /* rcvid, pid of the server */
        for (k = calls; k < calls + sizeof(calls) / sizeof(calls[0]); k++)
            if (k->pid != 0 && k->t_send != 0 && k->t_recv == 0 && k->server == (int)e->w[1] && k->rcvid == e->w[0])
                k->t_recv = e->t;
        break;
    case _NTO_TRACE_COMM_REPLY:                                  /* tid, pid of the client */
    case _NTO_TRACE_COMM_ERROR:
        if ((k = call_of((int)e->w[1], (int)e->w[0], 0)) != NULL && k->t_send != 0) k->t_reply = e->t;
        break;
    }
}

/* ---------------------------------------------- 5. time order */

static int by_time(const void *a, const void *b)
{
    const struct event *x = a, *y = b;
    if (x->t != y->t) return x->t < y->t ? -1 : 1;
    return x->seq < y->seq ? -1 : 1;
}

/*
 * The stream holds whole buffers, CPU by CPU, so it is not in time order.
 * An event may be handed on once every CPU has logged something later.
 * A CPU that has logged nothing for 3 seconds is not waited for.
 */
static void flush(void)
{
    uint64_t safe = UINT64_MAX;
    for (int c = 0; c < cpus; c++) {
        if (newest - cpu[c].last > 3 * cycles_per_sec) continue;
        if (cpu[c].last < safe) safe = cpu[c].last;
    }
    qsort(pend, npend, sizeof(*pend), by_time);
    size_t i = 0;
    while (i < npend && pend[i].t <= safe) handle(&pend[i++]);
    memmove(pend, pend + i, (npend - i) * sizeof(*pend));
    npend -= i;
}

/* ---------------------------------------------- 6. more events from the kernel */

/*
 * tracelogger's -F1 keeps every kernel call out of the trace. These calls put
 * four events back in: the entry and the exit of MsgSendv and MsgSendvnc, the
 * two kernel calls behind every MsgSend(). "Wide" makes the entry hold 12
 * bytes of the message, not 4.
 */
static void ask_for_send_calls(void)
{
    static const unsigned kercall[] = { __KER_MSG_SENDV, __KER_MSG_SENDVNC };
    static const unsigned side[]    = { _NTO_TRACE_KERCALLENTER, _NTO_TRACE_KERCALLEXIT };
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            if (TraceEvent(_NTO_TRACE_ADDEVENT, side[j], kercall[i]) == -1 ||
                TraceEvent(_NTO_TRACE_SETEVENTWIDE, side[j], kercall[i]) == -1) {
                perror("TraceEvent");
                die("the kernel did not take the events");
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
    ask_for_send_calls();            /* tracelogger is up: the first moment the kernel can be asked */

    printf("%-20s %-20s %-8s %9s %9s %9s  %s\n", "CLIENT", "SERVER", "TYPE", "WAIT ms", "SERVICE", "TOTAL", "RESULT");
    fflush(stdout);
    const unsigned char *r;
    while ((r = take(16)) != NULL) {
        record(r);
        if (have - pos < 16) {                                   /* nothing more is waiting: hand on what is safe */
            flush();
            /* One write() for the whole batch. Each write() is a message too, and is
             * traced: a tracer that writes line by line makes a call for every line. */
            fflush(stdout);
        }
        if (secs > 0 && newest - first > secs * cycles_per_sec) break;
    }
    stop_tracelogger();
    return 0;
}
