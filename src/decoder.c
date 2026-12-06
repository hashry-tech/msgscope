/*
 * decoder: see decoder.h.
 *
 * The stream, as measured on QNX 8.0.0 (docs/day-one-tests.md):
 *
 *   text header   "TRACE_HEADER_BEGIN::", then TRACE_<KEY>::<value> pairs with
 *                 nothing between them, ending in "TRACE_HEADER_END::"
 *   system page   TRACE_SYSPAGE_LEN:: bytes, skipped
 *   events        16 bytes each: four little-endian 32-bit words
 *                   header   bits 30-31  0 whole event, 1 first part, 2 middle, 3 last
 *                            bits 24-29  CPU
 *                            bits 10-14  class
 *                            bits  0-9   event number inside the class
 *                   time     low 32 bits, in CPU cycles
 *                   data, data
 *
 * Events come in buffers. A buffer belongs to one CPU and starts with a
 * control TIME event (the high 32 bits of the time) and a control BUFFER
 * event (its sequence number on that CPU). Inside a CPU the events are in
 * time order; across CPUs the buffers are not.
 *
 * The constants below are copied from <sys/trace.h>, <sys/states.h> and
 * <sys/kercalls.h> of QNX SDP 8.0. This file includes no QNX header, so it also builds on a
 * laptop.
 */
#include "decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CPUS      64
#define MAX_HEADER    8192
#define MAX_WORDS     64          /* data words kept per event: 256 bytes of name */
#define NAME_LEN      64
#define SILENT_SEC    3           /* a CPU with no events for this long no longer holds the others back */

/* header word */
#define H_STRUCT(h)   ((h) >> 30)
#define H_CPU(h)      (((h) >> 24) & 0x3fu)
#define H_CLASS(h)    (((h) >> 10) & 0x1fu)
#define H_EVENT(h)    ((h) & 0x3ffu)
enum { S_WHOLE = 0, S_FIRST = 1, S_MIDDLE = 2, S_LAST = 3 };

/* classes (_TRACE_*_C >> 10) */
enum { C_CONTROL = 1, C_KER = 2, C_PR_TH = 4, C_COMM = 7 };

/* kernel-call events: the call number, 0x80 on the exit, 0x200 on the 64-bit form */
enum { KER_MSG_SENDV = 11, KER_MSG_SENDVNC = 12, KER_CALL_MASK = 0x7f, KER_EXIT = 0x80, KER_64 = 0x200 };

/* control events (_TRACE_CONTROL_*) */
enum { CTL_TIME = 1, CTL_BUFFER = 2, CTL_DROPPED = 8 };

/* thread states (STATE_*); a thread event's number is the state the thread entered */
enum { ST_DEAD = 0, ST_RUNNING = 1, ST_READY = 2, ST_SEND = 4, ST_REPLY = 6,
       ST_CREATE = 24, ST_DESTROY = 25, ST_LAST = 63 };

/* process events (_TRACE_PR_TH_*) */
enum { PR_CREATE = 0x40, PR_DESTROY = 0x80, PR_CREATE_NAME = 0xc0, PR_DESTROY_NAME = 0x100, PR_THREAD_NAME = 0x140 };

/* communication events (_NTO_TRACE_COMM_*) */
enum { COMM_SMSG = 0, COMM_RMSG = 2, COMM_REPLY = 0xa, COMM_ERROR = 0xb };

struct item {
    uint64_t        cycles;
    struct ms_event ev;
    char            name[NAME_LEN];
};

struct cpu {
    struct item *q;                /* events waiting to be handed out, oldest at head */
    size_t       head, len, cap;
    int          seen;             /* at least one event came from this CPU */
    uint64_t     last;             /* time of its newest event, in cycles */
    int          have_msb;
    uint32_t     msb, last_lsb;
    int          have_seq;
    uint32_t     last_seq;
    int          pending;          /* an event in parts is being put together */
    uint32_t     p_hdr, p_ts, p_words[MAX_WORDS];
    int          p_n;
};

enum state { IN_HEADER, IN_SYSPAGE, IN_EVENTS, FAILED };

struct decoder {
    ms_event_cb          cb;
    void                *user;
    enum state           state;
    char                 err[160];
    char                 hdr[MAX_HEADER + 1];
    size_t               hdr_n;
    uint64_t             skip;            /* bytes of system page still to skip */
    unsigned char        part[16];        /* an event cut by a chunk boundary */
    size_t               part_n;
    int                  have_info;
    struct ms_trace_info info;
    struct cpu           cpu[MAX_CPUS];
    uint64_t             newest;          /* newest time seen on any CPU */
    uint64_t             first;           /* time of the first event */
    int                  have_first;
};

static int fail(struct decoder *d, const char *msg)
{
    snprintf(d->err, sizeof(d->err), "%s", msg);
    d->state = FAILED;
    return -1;
}

/* ---------------------------------------------------------------- header */

/* Copies the value of TRACE_<key>:: into out. The value runs to the next "TRACE_". */
static int header_value(const char *hdr, const char *key, char *out, size_t max)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "TRACE_%s::", key);
    const char *p = strstr(hdr, pat);
    if (p == NULL) { out[0] = '\0'; return 0; }
    p += strlen(pat);
    const char *end = strstr(p, "TRACE_");
    size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
    if (n >= max) n = max - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    return 1;
}

/* "Thu Dec  3 23:55:09 2026" -> seconds since midnight, or -1 */
static int time_of_day(const char *date)
{
    for (const char *p = date; *p != '\0'; p++) {
        int h, m, s;
        if (p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9' && p[2] == ':' &&
            sscanf(p, "%2d:%2d:%2d", &h, &m, &s) == 3)
            return h * 3600 + m * 60 + s;
    }
    return -1;
}

static int parse_header(struct decoder *d)
{
    char v[128];
    struct ms_trace_info *in = &d->info;

    header_value(d->hdr, "VER_MAJOR", v, sizeof(v));  in->ver_major = atoi(v);
    header_value(d->hdr, "VER_MINOR", v, sizeof(v));  in->ver_minor = atoi(v);
    if (in->ver_major != 2) {
        snprintf(d->err, sizeof(d->err),
                 "unknown trace version %d.%02d: msgscope reads version 2 (QNX 8.0)", in->ver_major, in->ver_minor);
        d->state = FAILED;
        return -1;
    }
    header_value(d->hdr, "LITTLE_ENDIAN", v, sizeof(v));
    if (strncmp(v, "TRUE", 4) != 0) return fail(d, "the trace is not little-endian: msgscope cannot read it");
    header_value(d->hdr, "ENCODING", v, sizeof(v));
    if (strncmp(v, "16 byte events", 14) != 0) return fail(d, "the trace does not use 16-byte events: msgscope cannot read it");

    header_value(d->hdr, "CYCLES_PER_SEC", v, sizeof(v));  in->cycles_per_sec = strtoull(v, NULL, 10);
    if (in->cycles_per_sec == 0) return fail(d, "the trace header has no clock rate (TRACE_CYCLES_PER_SEC)");
    header_value(d->hdr, "CPU_NUM", v, sizeof(v));  in->cpus = atoi(v);
    if (in->cpus < 1 || in->cpus > MAX_CPUS) return fail(d, "the trace header has a CPU count msgscope cannot use");
    header_value(d->hdr, "SYSPAGE_LEN", v, sizeof(v));  d->skip = strtoull(v, NULL, 10);
    header_value(d->hdr, "BOOT_DATE", v, sizeof(v));  in->boot_tod_s = time_of_day(v);
    header_value(d->hdr, "SYS_RELEASE", in->release, sizeof(in->release));
    header_value(d->hdr, "MACHINE", in->machine, sizeof(in->machine));
    d->have_info = 1;
    return 0;
}

/* ---------------------------------------------------------------- the per-CPU queues */

static uint64_t to_ns(const struct decoder *d, uint64_t cycles)
{
    uint64_t cps = d->info.cycles_per_sec;
    return cycles / cps * 1000000000ULL + cycles % cps * 1000000000ULL / cps;
}

static struct item *push(struct decoder *d, struct cpu *c, uint64_t cycles)
{
    if (c->head + c->len == c->cap) {
        if (c->head > 0) {                               /* make room at the front first */
            memmove(c->q, c->q + c->head, c->len * sizeof(*c->q));
            c->head = 0;
        }
        if (c->len == c->cap) {
            size_t cap = c->cap ? c->cap * 2 : 1024;
            struct item *q = realloc(c->q, cap * sizeof(*q));
            if (q == NULL) return NULL;
            c->q = q;
            c->cap = cap;
        }
    }
    struct item *it = &c->q[c->head + c->len++];
    memset(it, 0, sizeof(*it));
    it->cycles = cycles;
    it->ev.t_ns = to_ns(d, cycles);
    return it;
}

/* Is CPU o out of the picture: silent for so long that we stop waiting for it? */
static int silent(const struct decoder *d, int o)
{
    uint64_t limit = (uint64_t)SILENT_SEC * d->info.cycles_per_sec;
    if (d->cpu[o].seen) return d->newest - d->cpu[o].last > limit;
    return d->have_first && d->newest - d->first > limit;
}

/*
 * Hands out events in time order, with the CPU number breaking a tie. An
 * event is safe to hand out when no other CPU can still log an earlier one:
 * each other CPU has already logged something later. At the end of the
 * stream (final) everything goes.
 */
static void drain(struct decoder *d, int final)
{
    int ncpu = d->info.cpus;
    for (;;) {
        int best = -1;
        for (int c = 0; c < MAX_CPUS; c++) {
            if (d->cpu[c].len == 0) continue;
            if (best < 0 || d->cpu[c].q[d->cpu[c].head].cycles < d->cpu[best].q[d->cpu[best].head].cycles)
                best = c;
        }
        if (best < 0) return;
        struct item *it = &d->cpu[best].q[d->cpu[best].head];

        if (!final) {
            for (int o = 0; o < ncpu; o++) {
                if (o == best || silent(d, o)) continue;
                if (!d->cpu[o].seen) return;
                if (it->cycles > d->cpu[o].last) return;
                if (it->cycles == d->cpu[o].last && best > o) return;
            }
        }
        if (it->ev.type == MS_PROC_NAME || it->ev.type == MS_THREAD_NAME) it->ev.name = it->name;
        d->cpu[best].head++;
        d->cpu[best].len--;
        if (d->cpu[best].len == 0) d->cpu[best].head = 0;
        if (d->cb != NULL) d->cb(&it->ev, d->user);      /* `it` stays valid: the queue is not touched in between */
    }
}

/* ---------------------------------------------------------------- one whole event */

static void copy_name(char *out, const uint32_t *w, int n)
{
    size_t bytes = (size_t)n * 4;
    if (bytes >= NAME_LEN) bytes = NAME_LEN - 1;
    memcpy(out, w, bytes);                               /* little-endian words are the name's bytes in order */
    out[bytes] = '\0';
}

static void whole_event(struct decoder *d, int cpu_no, uint32_t hdr, uint32_t ts, const uint32_t *w, int n)
{
    struct cpu *c = &d->cpu[cpu_no];
    unsigned cls = H_CLASS(hdr), evno = H_EVENT(hdr);

    /* the full time */
    if (cls == C_CONTROL && evno == CTL_TIME) {
        if (n >= 2) { c->msb = w[0]; c->last_lsb = w[1]; c->have_msb = 1; }
        return;
    }
    if (!c->have_msb) return;                            /* no TIME event yet on this CPU: we cannot date it */
    if (ts < c->last_lsb && c->last_lsb - ts > 0x80000000u) c->msb++;   /* the low half wrapped */
    c->last_lsb = ts;
    uint64_t cycles = ((uint64_t)c->msb << 32) | ts;

    c->seen = 1;
    c->last = cycles;
    if (cycles > d->newest) d->newest = cycles;
    if (!d->have_first) { d->first = cycles; d->have_first = 1; }

    struct item *it;
    if (cls == C_CONTROL) {
        if (evno == CTL_BUFFER && n >= 1) {
            int jump = c->have_seq && w[0] != c->last_seq + 1;
            c->last_seq = w[0];
            c->have_seq = 1;
            if (!jump) return;
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_GAP;                        /* buffers are missing; the kernel does not say how many events */
            it->ev.cpu = cpu_no;
        } else if (evno == CTL_DROPPED && n >= 1) {
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_GAP;
            it->ev.cpu = cpu_no;
            it->ev.dropped = w[0];
        }
        return;
    }

    if (cls == C_KER) {
        /*
         * Kernel calls. msgscope asks the kernel for the entry and the exit
         * of the two send calls only (ktrace.c); a file recorded by hand may
         * hold every call. Only the three shapes measured on QNX 8.0 are
         * read (docs/message-types-test.md). Anything else gives no event,
         * and the call is then shown without a type or a result code.
         */
        unsigned call = evno & KER_CALL_MASK;
        if (call != KER_MSG_SENDV && call != KER_MSG_SENDVNC) return;
        if (!(evno & KER_EXIT)) {
            /* entry: coid, sparts (2 words), rparts (2 words), then the first 12 bytes of the message */
            if (!(evno & KER_64) || n < 8) return;
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_KSEND;
            it->ev.cpu = cpu_no;
            it->ev.mtype = w[5] & 0xffffu;               /* a QNX message starts with its type, then its subtype */
            it->ev.msub = w[5] >> 16;
        } else if (evno & KER_64) {
            /* exit, it worked: the value returned (2 words), then the first 12 bytes of the reply */
            if (n < 2) return;
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_KEXIT;
            it->ev.cpu = cpu_no;
            it->ev.status = (int64_t)((uint64_t)w[1] << 32 | w[0]);
        } else {
            /* exit, it failed: -1, then the error number */
            if (n != 2 || w[0] != 0xffffffffu || w[1] == 0) return;
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_KEXIT;
            it->ev.cpu = cpu_no;
            it->ev.err = (int)w[1];
        }
        return;
    }

    if (cls == C_PR_TH) {
        if (evno <= ST_LAST) {                           /* a thread entered this state: pid, tid, [priority, policy] */
            /* THDESTROY is skipped: the thread keeps running after it and still
             * sends messages (on exec and on exit). THDEAD is the real end. */
            if (evno == ST_DESTROY || n < 2) return;
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.cpu = cpu_no;
            it->ev.pid = (int)w[0];
            it->ev.tid = (int)w[1];
            it->ev.prio = n >= 3 ? (int)w[2] : 0;
            switch (evno) {
            case ST_RUNNING: it->ev.type = MS_RUNNING; break;
            case ST_READY:   it->ev.type = MS_READY; break;
            case ST_SEND:
            case ST_REPLY:   it->ev.type = MS_BLOCKED; break;
            case ST_DEAD:    it->ev.type = MS_DEAD; break;
            case ST_CREATE:  it->ev.type = MS_CREATED; break;
            default:         it->ev.type = MS_OTHER_STATE; break;
            }
        } else if (evno == PR_CREATE_NAME && n >= 3) {   /* ppid, pid, name */
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_PROC_NAME;
            it->ev.cpu = cpu_no;
            it->ev.pid = (int)w[1];
            copy_name(it->name, w + 2, n - 2);
        } else if (evno == PR_THREAD_NAME && n >= 3) {   /* pid, tid, name */
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_THREAD_NAME;
            it->ev.cpu = cpu_no;
            it->ev.pid = (int)w[0];
            it->ev.tid = (int)w[1];
            copy_name(it->name, w + 2, n - 2);
        } else if (evno == PR_CREATE && n >= 2) {        /* ppid, pid */
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_PROC_NEW;
            it->ev.cpu = cpu_no;
            it->ev.pid = (int)w[1];
            it->ev.tid = (int)w[0];                      /* the parent, see tracker.h */
        } else if ((evno == PR_DESTROY || evno == PR_DESTROY_NAME) && n >= 2) {   /* ppid, pid */
            if ((it = push(d, c, cycles)) == NULL) return;
            it->ev.type = MS_PROC_GONE;
            it->ev.cpu = cpu_no;
            it->ev.pid = (int)w[1];
        }
        return;
    }

    if (cls == C_COMM && n >= 2) {
        enum ms_ev type;
        switch (evno) {
        case COMM_SMSG:  type = MS_SMSG; break;
        case COMM_RMSG:  type = MS_RMSG; break;
        case COMM_REPLY: type = MS_REPLY; break;
        case COMM_ERROR: type = MS_ERROR; break;
        default: return;                                 /* pulses and signals are not decoded */
        }
        if ((it = push(d, c, cycles)) == NULL) return;
        it->ev.type = type;
        it->ev.cpu = cpu_no;
        if (type == MS_SMSG || type == MS_RMSG) {        /* rcvid, pid of the server */
            it->ev.rcvid = (int64_t)w[0];
            it->ev.pid = (int)w[1];
        } else {                                         /* tid, pid of the client thread */
            it->ev.tid = (int)w[0];
            it->ev.pid = (int)w[1];
        }
    }
}

/* One 16-byte record. Puts events in parts together, per CPU. */
static void record(struct decoder *d, const unsigned char *p)
{
    uint32_t w[4];
    for (int i = 0; i < 4; i++)
        w[i] = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;

    int         cpu_no = (int)H_CPU(w[0]);
    struct cpu *c = &d->cpu[cpu_no];

    switch (H_STRUCT(w[0])) {
    case S_WHOLE:
        c->pending = 0;
        whole_event(d, cpu_no, w[0], w[1], w + 2, 2);
        break;
    case S_FIRST:
        c->pending = 1;
        c->p_hdr = w[0]; c->p_ts = w[1];
        c->p_words[0] = w[2]; c->p_words[1] = w[3];
        c->p_n = 2;
        break;
    case S_MIDDLE:
    case S_LAST:
        if (!c->pending) break;                          /* a part with no start: skip it */
        if (c->p_n + 2 <= MAX_WORDS) {
            c->p_words[c->p_n++] = w[2];
            c->p_words[c->p_n++] = w[3];
        }
        if (H_STRUCT(w[0]) == S_LAST) {
            c->pending = 0;
            whole_event(d, cpu_no, c->p_hdr, c->p_ts, c->p_words, c->p_n);
        }
        break;
    }
}

/* ---------------------------------------------------------------- the byte stream */

struct decoder *decoder_new(ms_event_cb cb, void *user)
{
    struct decoder *d = calloc(1, sizeof(*d));
    if (d == NULL) return NULL;
    d->cb = cb;
    d->user = user;
    d->state = IN_HEADER;
    return d;
}

void decoder_free(struct decoder *d)
{
    if (d == NULL) return;
    for (int c = 0; c < MAX_CPUS; c++) free(d->cpu[c].q);
    free(d);
}

int decoder_feed(struct decoder *d, const void *data, size_t len)
{
    static const char BEGIN[] = "TRACE_HEADER_BEGIN::";
    static const char END[]   = "TRACE_HEADER_END::";
    const unsigned char *p = data;

    if (d->state == FAILED) return -1;

    while (len > 0) {
        if (d->state == IN_HEADER) {
            d->hdr[d->hdr_n++] = (char)*p++;
            len--;
            size_t n = d->hdr_n;
            if (n <= sizeof(BEGIN) - 1 && memcmp(d->hdr, BEGIN, n) != 0)
                return fail(d, "this is not a QNX kernel trace: it does not start with TRACE_HEADER_BEGIN::");
            if (n >= sizeof(END) - 1 && memcmp(d->hdr + n - (sizeof(END) - 1), END, sizeof(END) - 1) == 0) {
                d->hdr[n] = '\0';
                if (parse_header(d) != 0) return -1;
                d->state = d->skip > 0 ? IN_SYSPAGE : IN_EVENTS;
            } else if (n >= MAX_HEADER) {
                return fail(d, "the trace header does not end: msgscope cannot read this stream");
            }
        } else if (d->state == IN_SYSPAGE) {
            size_t n = len < d->skip ? len : (size_t)d->skip;
            p += n; len -= n; d->skip -= n;
            if (d->skip == 0) d->state = IN_EVENTS;
        } else {
            if (d->part_n > 0 || len < 16) {             /* finish a record cut by a chunk boundary */
                size_t n = 16 - d->part_n < len ? 16 - d->part_n : len;
                memcpy(d->part + d->part_n, p, n);
                d->part_n += n; p += n; len -= n;
                if (d->part_n == 16) { record(d, d->part); d->part_n = 0; }
            } else {
                record(d, p);
                p += 16; len -= 16;
            }
        }
    }
    if (d->state == IN_EVENTS) drain(d, 0);
    return 0;
}

void decoder_finish(struct decoder *d)
{
    if (d->state == IN_EVENTS) drain(d, 1);
}

const char *decoder_error(const struct decoder *d)
{
    return d->err[0] != '\0' ? d->err : NULL;
}

const struct ms_trace_info *decoder_info(const struct decoder *d)
{
    return d->have_info ? &d->info : NULL;
}
