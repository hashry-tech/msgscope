/*
 * Tests for the decoder, and for the decoder and tracker together on
 * traces recorded on QNX 8.0 (tests/fixtures/, see docs/day-one-tests.md).
 *
 * Runs on any machine, from the top of the repo: make host-test
 *
 * The expected numbers come from QNX's own traceprinter, run on the same
 * files, and from what the demo client printed while the trace was recorded.
 */
#include "t.h"
#include "../src/decoder.h"
#include "../src/names.h"

#include <stdlib.h>

/* ---------------------------------------------------------------- helpers */

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) { printf("    cannot open %s (run from the top of the repo)\n", path); *len = 0; return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *p = malloc((size_t)n);
    *len = fread(p, 1, (size_t)n, f);
    fclose(f);
    return p;
}

struct tally {
    unsigned long long n[MS_GAP + 1];  /* events per ms_ev type; MS_GAP is the last one */
    unsigned long long total, back;    /* back: events earlier than the one before */
    uint64_t           last_t, sum;    /* sum: a checksum over everything handed out */
    unsigned long long lost;
};

static void on_event(const struct ms_event *ev, void *user)
{
    struct tally *t = user;
    t->n[ev->type]++;
    t->total++;
    if (ev->t_ns < t->last_t) t->back++;
    t->last_t = ev->t_ns;
    t->sum = t->sum * 1099511628211ULL + ev->t_ns + (uint64_t)ev->type * 7 + (uint64_t)ev->cpu * 13
           + (uint64_t)ev->pid * 17 + (uint64_t)ev->tid * 19 + (uint64_t)ev->rcvid * 23;
    if (ev->name != NULL) for (const char *p = ev->name; *p; p++) t->sum = t->sum * 31 + (unsigned char)*p;
    if (ev->type == MS_GAP) t->lost += ev->dropped;
}

/* Decodes a whole file in chunks of `chunk` bytes. Returns 0, or -1 on a decoder error. */
static int decode_file(const char *path, size_t chunk, struct tally *t, struct ms_trace_info *info)
{
    size_t len;
    unsigned char *data = load(path, &len);
    memset(t, 0, sizeof(*t));
    if (data == NULL) return -1;
    struct decoder *d = decoder_new(on_event, t);
    int rc = 0;
    for (size_t off = 0; off < len && rc == 0; off += chunk)
        rc = decoder_feed(d, data + off, len - off < chunk ? len - off : chunk);
    if (rc == 0) decoder_finish(d);
    if (info != NULL && decoder_info(d) != NULL) *info = *decoder_info(d);
    decoder_free(d);
    free(data);
    return rc;
}

/* ---------------------------------------------------------------- the decoder alone */

static void test_decoder_header(void)
{
    struct tally t; struct ms_trace_info info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 65536, &t, &info), 0);
    CHECK_EQ(info.ver_major, 2);
    CHECK_EQ(info.ver_minor, 1);
    CHECK_EQ(info.cycles_per_sec, 3553914434ULL);
    CHECK_EQ(info.cpus, 2);
    CHECK_EQ(info.boot_tod_s, 23 * 3600 + 55 * 60 + 9);      /* TRACE_BOOT_DATE:: Thu Dec  3 23:55:09 2026 */
    CHECK_STR(info.release, "8.0.0");
    CHECK_STR(info.machine, "x86pc");
}

static void test_decoder_counts(void)            /* the counts traceprinter gave for the same file */
{
    struct tally t;
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 65536, &t, NULL), 0);
    CHECK_EQ(t.n[MS_SMSG], 602);                  /* COMM:SND_MESSAGE */
    CHECK_EQ(t.n[MS_RMSG], 602);                  /* COMM:REC_MESSAGE */
    CHECK_EQ(t.n[MS_REPLY], 554);                 /* COMM:REPLY_MESSAGE */
    CHECK_EQ(t.n[MS_ERROR], 48);                  /* COMM:MSG_ERROR */
    CHECK_EQ(t.n[MS_RUNNING], 2346);              /* THREAD:THRUNNING */
    CHECK_EQ(t.n[MS_READY], 1730);                /* THREAD:THREADY */
    CHECK_EQ(t.n[MS_BLOCKED], 603);               /* THREPLY 603, THSEND 0 */
    CHECK_EQ(t.n[MS_DEAD], 14);                   /* THDEAD. The 17 THDESTROY are skipped: the thread runs on. */
    CHECK_EQ(t.n[MS_CREATED], 133);               /* THREAD:THCREATE */
    CHECK_EQ(t.n[MS_OTHER_STATE], 776 + 5 + 17 + 12 + 34 + 40 + 4 + 465 + 22 + 7 + 15 + 1);
    CHECK_EQ(t.n[MS_PROC_NEW], 6);                /* PROCESS:PROCCREATE */
    CHECK_EQ(t.n[MS_PROC_NAME], 30);              /* PROCESS:PROCCREATE_NAME */
    CHECK_EQ(t.n[MS_THREAD_NAME], 92);            /* PROCESS:PROCTHREAD_NAME */
    CHECK_EQ(t.n[MS_PROC_GONE], 6);               /* PROCESS:PROCDESTROY */
    CHECK_EQ(t.n[MS_GAP], 0);
}

static void test_decoder_time_order(void)        /* the file holds whole buffers per CPU; we hand out by time */
{
    struct tally t;
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 65536, &t, NULL), 0);
    CHECK(t.total > 7000);
    CHECK_EQ(t.back, 0);
    CHECK_EQ(decode_file("tests/fixtures/t3e.kev", 4096, &t, NULL), 0);
    CHECK_EQ(t.back, 0);
}

static void test_decoder_chunks(void)            /* any chunk size gives the same events in the same order */
{
    struct tally whole, bytes, odd;
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 1 << 20, &whole, NULL), 0);
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 1, &bytes, NULL), 0);
    CHECK_EQ(decode_file("tests/fixtures/t3a.kev", 4099, &odd, NULL), 0);
    CHECK(whole.total > 7000);
    CHECK_EQ(bytes.total, whole.total);
    CHECK_EQ(odd.total, whole.total);
    CHECK(bytes.sum == whole.sum);
    CHECK(odd.sum == whole.sum);
}

static void test_decoder_emits_before_the_end(void)   /* a live stream must not wait for its end */
{
    size_t len;
    unsigned char *data = load("tests/fixtures/t3a.kev", &len);
    struct tally t; memset(&t, 0, sizeof(t));
    struct decoder *d = decoder_new(on_event, &t);
    CHECK(data != NULL);
    if (data != NULL) {
        CHECK_EQ(decoder_feed(d, data, len / 2), 0);
        CHECK(t.total > 1000);                    /* half the file is in: much of it is already out */
        unsigned long long before = t.total;
        CHECK_EQ(decoder_feed(d, data + len / 2, len - len / 2), 0);
        decoder_finish(d);
        CHECK(t.total > before);
    }
    decoder_free(d);
    free(data);
}

static void test_decoder_gap(void)               /* trace t4: the kernel dropped events */
{
    struct tally t;
    CHECK_EQ(decode_file("tests/fixtures/t4.kev", 65536, &t, NULL), 0);
    CHECK(t.n[MS_GAP] >= 28 + 2);                 /* 28 DROPPED events, and the buffer numbers jump on both CPUs */
    CHECK(t.lost >= 2484);                        /* the first DROPPED event alone said 2484 */
    CHECK_EQ(t.back, 0);
}

static void test_decoder_unknown_version(void)
{
    static const char hdr[] =
        "TRACE_HEADER_BEGIN::TRACE_DATE::Fri Dec  4 00:39:43 2026TRACE_VER_MAJOR::9TRACE_VER_MINOR::00"
        "TRACE_LITTLE_ENDIAN::TRUETRACE_ENCODING::16 byte eventsTRACE_CYCLES_PER_SEC::1000TRACE_CPU_NUM::1"
        "TRACE_SYSPAGE_LEN::0TRACE_HEADER_END::";
    struct tally t; memset(&t, 0, sizeof(t));
    struct decoder *d = decoder_new(on_event, &t);
    CHECK_EQ(decoder_feed(d, hdr, sizeof(hdr) - 1), -1);
    CHECK(decoder_error(d) != NULL);
    if (decoder_error(d) != NULL) CHECK(strstr(decoder_error(d), "version 9") != NULL);
    CHECK_EQ(decoder_feed(d, hdr, 10), -1);       /* it stays refused */
    CHECK_EQ(t.total, 0);
    decoder_free(d);
}

static void test_decoder_not_a_trace(void)
{
    static const char junk[] = "#!/bin/sh\necho this is not a kernel trace\n";
    struct tally t; memset(&t, 0, sizeof(t));
    struct decoder *d = decoder_new(on_event, &t);
    CHECK_EQ(decoder_feed(d, junk, sizeof(junk) - 1), -1);
    CHECK(decoder_error(d) != NULL);
    decoder_free(d);
}

static void test_decoder_cut_short(void)         /* a stream that ends in the middle: no crash, what came is handed out */
{
    size_t len;
    unsigned char *data = load("tests/fixtures/t3a.kev", &len);
    CHECK(data != NULL);
    if (data == NULL) return;
    size_t cuts[] = { 0, 5, 300, 528, 1000, 2912, 2913, 2925, 50007, len - 7 };
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        struct tally t; memset(&t, 0, sizeof(t));
        struct decoder *d = decoder_new(on_event, &t);
        CHECK_EQ(decoder_feed(d, data, cuts[i]), 0);
        decoder_finish(d);
        CHECK_EQ(t.back, 0);
        if (cuts[i] > 50000) CHECK(t.total > 100);
        decoder_free(d);
    }
    free(data);
}

/* ---------------------------------------------------------------- the send events */

/*
 * A small stream made by hand: the header, then events on CPU 0. The clock
 * runs at 1,000,000,000 cycles a second, so a cycle is a nanosecond.
 * The shapes below are the ones measured on QNX 8.0 (docs/message-types-test.md).
 */
struct stream { unsigned char b[4096]; size_t n; };

static void s_word(struct stream *s, uint32_t w)
{
    for (int i = 0; i < 4; i++) s->b[s->n++] = (unsigned char)(w >> (8 * i));
}

/* One event with nw data words (an even number): one record, or first, middle and last parts. */
static void s_event(struct stream *s, unsigned cls, unsigned ev, uint32_t ts, const uint32_t *w, int nw)
{
    for (int i = 0; i < nw; i += 2) {
        unsigned part = nw == 2 ? 0u : i == 0 ? 1u : i + 2 == nw ? 3u : 2u;
        s_word(s, part << 30 | cls << 10 | ev);
        s_word(s, ts);
        s_word(s, w[i]);
        s_word(s, w[i + 1]);
    }
}

static void s_start(struct stream *s)
{
    static const char hdr[] =
        "TRACE_HEADER_BEGIN::TRACE_DATE::Fri Dec  4 00:39:43 2026TRACE_VER_MAJOR::2TRACE_VER_MINOR::01"
        "TRACE_LITTLE_ENDIAN::TRUETRACE_ENCODING::16 byte eventsTRACE_CYCLES_PER_SEC::1000000000TRACE_CPU_NUM::1"
        "TRACE_SYSPAGE_LEN::0TRACE_HEADER_END::";
    memcpy(s->b, hdr, sizeof(hdr) - 1);
    s->n = sizeof(hdr) - 1;
    uint32_t time[2] = { 0, 0 };                  /* control TIME: the high half of the clock, then the low half */
    s_event(s, 1, 1, 0, time, 2);
}

/* Decodes the stream and keeps the events of the two new kinds. */
struct kev { struct ms_event ev[16]; int n; unsigned long long others; };
static void k_event(const struct ms_event *ev, void *user)
{
    struct kev *k = user;
    if (ev->type == MS_KSEND || ev->type == MS_KEXIT) { if (k->n < 16) k->ev[k->n] = *ev; k->n++; }
    else k->others++;
}
static void s_decode(const struct stream *s, struct kev *k)
{
    memset(k, 0, sizeof(*k));
    struct decoder *d = decoder_new(k_event, k);
    CHECK_EQ(decoder_feed(d, s->b, s->n), 0);
    decoder_finish(d);
    decoder_free(d);
}

enum { KER = 2, SENDV = 11, SENDVNC = 12, K_EXIT = 0x80, K_64 = 0x200 };

static void test_decoder_send_entry(void)
{
    struct stream s; struct kev k;
    s_start(&s);
    /* coid, sparts (2 words), rparts (2 words), then the first 12 bytes of the message */
    uint32_t write[8] = { 3, 1, 0, 1, 0, 0x00000102, 64, 0 };              /* _IO_WRITE */
    uint32_t open[8]  = { 0x40000001, 2, 0, 1, 0, 0x00020100, 0x1234, 0 }; /* _IO_CONNECT, subtype _IO_CONNECT_OPEN */
    s_event(&s, KER, K_64 | SENDV, 1000, write, 8);
    s_event(&s, KER, K_64 | SENDVNC, 2000, open, 8);
    s_decode(&s, &k);
    CHECK_EQ(k.n, 2);
    CHECK_EQ(k.ev[0].type, MS_KSEND);
    CHECK_EQ(k.ev[0].cpu, 0);
    CHECK_EQ(k.ev[0].t_ns, 1000);
    CHECK_EQ(k.ev[0].mtype, 0x102);
    CHECK_EQ(k.ev[0].msub, 0);
    CHECK_EQ(k.ev[1].type, MS_KSEND);
    CHECK_EQ(k.ev[1].mtype, 0x100);
    CHECK_EQ(k.ev[1].msub, 2);
}

static void test_decoder_send_exit_ok(void)
{
    struct stream s; struct kev k;
    s_start(&s);
    uint32_t wrote[6] = { 64, 0, 0, 0, 0, 0 };                  /* status (2 words), then 12 bytes of the reply, a pad */
    uint32_t big[6]   = { 5, 1, 0, 0, 0, 0 };                   /* a status past 32 bits */
    s_event(&s, KER, K_64 | K_EXIT | SENDV, 1000, wrote, 6);
    s_event(&s, KER, K_64 | K_EXIT | SENDVNC, 2000, big, 6);
    s_decode(&s, &k);
    CHECK_EQ(k.n, 2);
    CHECK_EQ(k.ev[0].type, MS_KEXIT);
    CHECK_EQ(k.ev[0].err, 0);
    CHECK_EQ(k.ev[0].status, 64);
    CHECK_EQ(k.ev[0].t_ns, 1000);
    CHECK_EQ(k.ev[1].err, 0);
    CHECK_EQ(k.ev[1].status, (1LL << 32) + 5);
}

static void test_decoder_send_exit_error(void)
{
    struct stream s; struct kev k;
    s_start(&s);
    uint32_t timed_out[2] = { 0xffffffffu, 260 };               /* -1, then the error number: ETIMEDOUT */
    uint32_t no_entry[2]  = { 0xffffffffu, 2 };                 /* ENOENT */
    s_event(&s, KER, K_EXIT | SENDV, 1000, timed_out, 2);
    s_event(&s, KER, K_EXIT | SENDVNC, 2000, no_entry, 2);
    s_decode(&s, &k);
    CHECK_EQ(k.n, 2);
    CHECK_EQ(k.ev[0].type, MS_KEXIT);
    CHECK_EQ(k.ev[0].err, 260);
    CHECK_EQ(k.ev[1].type, MS_KEXIT);
    CHECK_EQ(k.ev[1].err, 2);
}

static void test_decoder_other_kernel_calls_are_skipped(void)   /* edge case: a file recorded with every kernel call on */
{
    struct stream s; struct kev k;
    s_start(&s);
    uint32_t w8[8] = { 3, 1, 0, 1, 0, 0x102, 0, 0 }, w6[6] = { 0, 0, 0, 0, 0, 0 }, w2[2] = { 0xffffffffu, 4 };
    s_event(&s, KER, K_64 | 14, 1000, w8, 8);                   /* MsgReceivev, in the shape of a send's entry */
    s_event(&s, KER, K_64 | K_EXIT | 14, 2000, w6, 6);
    s_event(&s, KER, K_EXIT | 10, 3000, w2, 2);
    s_event(&s, KER, K_64 | 13, 4000, w8, 8);
    s_decode(&s, &k);
    CHECK_EQ(k.n, 0);
    CHECK_EQ(k.others, 0);
}

static void test_decoder_unknown_shape_gives_no_event(void)     /* edge case: only the measured shapes are read */
{
    struct stream s; struct kev k;
    s_start(&s);
    uint32_t w2[2] = { 3, 0x102 }, w4[4] = { 3, 1, 0, 0x102 }, ok32[2] = { 64, 0 }, err0[2] = { 0xffffffffu, 0 };
    s_event(&s, KER, SENDV, 1000, w2, 2);                       /* an entry in the short form: not measured */
    s_event(&s, KER, K_64 | SENDV, 2000, w4, 4);                /* an entry with too few words */
    s_event(&s, KER, K_EXIT | SENDV, 3000, ok32, 2);            /* an exit in the short form that is not a failure */
    s_event(&s, KER, K_EXIT | SENDV, 4000, err0, 2);            /* a failure with error number 0 */
    s_decode(&s, &k);
    CHECK_EQ(k.n, 0);
}

static void count_sends(const struct ms_event *ev, void *user)
{
    unsigned long long *n = user;                 /* entries, exits, failed exits, entries of the demo's type */
    if (ev->type == MS_KSEND) { n[0]++; if (ev->mtype == 0x200) n[3]++; }
    if (ev->type == MS_KEXIT) { n[1]++; if (ev->err != 0) n[2]++; }
}

static void test_decoder_send_counts(void)       /* t9a: the counts traceprinter gave for the same file */
{
    size_t len;
    unsigned char *data = load("tests/fixtures/t9a.kev", &len);
    unsigned long long n[4] = { 0, 0, 0, 0 };
    CHECK(data != NULL);
    if (data == NULL) return;
    struct decoder *d = decoder_new(count_sends, n);
    CHECK_EQ(decoder_feed(d, data, len), 0);
    decoder_finish(d);
    decoder_free(d);
    free(data);
    CHECK_EQ(n[0], 219 + 101);                    /* KER_CALL: 219 MSG_SENDV, 101 MSG_SENDVNC */
    CHECK_EQ(n[1], 219 + 101);                    /* KER_EXIT: the same */
    CHECK_EQ(n[2], 6 + 36 + 1);                   /* exits with errno 13, 2 and 89 */
    CHECK_EQ(n[3], 5);                            /* the demo client's 5 calls, type 0x200 */
}

/* ---------------------------------------------------------------- decoder and tracker together */

struct run {
    struct tracker *tr;
    struct names   *names;
    struct ms_call  call[64];           /* calls from `client` to `server` only */
    int             n, client, server;
    char            cname[32], sname[32];
    unsigned long long all, bad_times, unblocked;
    unsigned long long typed, coded, typed_no_code, errors;   /* calls with a type, with a result code, ... */
    unsigned long long spawns, spawns_not_ok;                  /* _PROC_SPAWN calls, and those not shown as worked */
};

static void run_call(const struct ms_call *c, void *user)
{
    struct run *r = user;
    r->all++;
    if (c->result == MS_UNBLOCKED) r->unblocked++;
    if (c->has_type) r->typed++;
    if (c->has_code) r->coded++;
    if (c->has_type && !c->has_code) r->typed_no_code++;
    if (c->has_code && c->err != 0) r->errors++;
    if (c->has_type && c->mtype == 0x010) {
        r->spawns++;
        if (c->result == MS_UNBLOCKED || !c->has_code || c->err != 0) r->spawns_not_ok++;
    }
    if (c->t_end < c->t_send || (c->t_recv != 0 && (c->t_recv < c->t_send || c->t_recv > c->t_end))) r->bad_times++;
    if (c->cpid == r->client && c->spid == r->server) {
        if (r->n < 64) r->call[r->n] = *c;
        r->n++;
        /* the names as a view would see them: when the call is handed out */
        const char *cn = names_get(r->names, c->cpid), *sn = names_get(r->names, c->spid);
        snprintf(r->cname, sizeof(r->cname), "%s", cn != NULL ? cn : "(null)");
        snprintf(r->sname, sizeof(r->sname), "%s", sn != NULL ? sn : "(null)");
    }
}

static void run_event(const struct ms_event *ev, void *user)
{
    struct run *r = user;
    names_feed(r->names, ev);
    tracker_feed(r->tr, ev);
}

static void run_file(struct run *r, const char *path, int server, int client)
{
    size_t len;
    unsigned char *data = load(path, &len);
    memset(r, 0, sizeof(*r));
    r->client = client; r->server = server;
    r->names = names_new();
    r->tr = tracker_new(run_call, r);
    struct decoder *d = decoder_new(run_event, r);
    if (data != NULL && decoder_feed(d, data, len) == 0) decoder_finish(d);
    tracker_flush(r->tr);                /* as main() does when the stream ends */
    decoder_free(d);
    free(data);
}

static void run_done(struct run *r) { tracker_free(r->tr); names_free(r->names); }

static double ms_between(uint64_t a, uint64_t b) { return (double)(b - a) / 1e6; }
#define CHECK_NEAR(value, expected, slack) do { \
    double t_v = (value), t_e = (expected); \
    if (t_v < t_e - (slack) || t_v > t_e + (slack)) { \
        printf("    FAIL %s:%d: %s is %.3f, expected %.3f +/- %.3f\n", __FILE__, __LINE__, #value, t_v, t_e, (double)(slack)); t_cur++; } \
} while (0)

static void test_fixture_normal_calls(void)      /* t3a: demo_server --busy-ms 20 --work-ms 50, 2 calls */
{
    struct run r;
    run_file(&r, "tests/fixtures/t3a.kev", 2441238, 2502680);
    CHECK_STR(r.sname, "demo_server");
    CHECK_STR(r.cname, "demo_client");
    CHECK(names_get(r.names, 2502680) == NULL);    /* the client has exited by the end of the trace */
    CHECK_EQ(r.n, 2);
    CHECK_EQ(r.call[0].result, MS_REPLIED);
    CHECK_EQ(r.call[1].result, MS_REPLIED);
    CHECK_EQ(r.call[0].ctid, 1);
    CHECK_EQ(r.call[0].stid, 1);
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 51.3, 0.3);   /* the client printed 51.3 ms */
    CHECK_NEAR(ms_between(r.call[1].t_send, r.call[1].t_end), 51.7, 0.3);   /* and 51.7 ms */
    CHECK(r.call[0].t_recv != 0);
    CHECK_NEAR(ms_between(r.call[0].t_recv, r.call[0].t_end), 50.0, 1.5);   /* --work-ms 50 */
    CHECK(r.all > 500);                            /* the rest of the system: 554 replies and 48 status replies in all */
    CHECK_EQ(r.bad_times, 0);
    CHECK_EQ(tracker_counts(r.tr)->gaps, 0);
    run_done(&r);
}

static void test_fixture_timeout_send_blocked(void)   /* t3c: --busy-ms 300, client timeout 100 ms */
{
    struct run r;
    run_file(&r, "tests/fixtures/t3c.kev", 2744342, 2805784);
    CHECK_EQ(r.n, 3);
    CHECK_EQ(r.call[0].result, MS_REPLIED);
    CHECK_EQ(r.call[1].result, MS_UNBLOCKED);      /* "call 2: no reply after 102.1 ms" */
    CHECK_EQ(r.call[2].result, MS_REPLIED);
    CHECK_NEAR(ms_between(r.call[1].t_send, r.call[1].t_end), 102.1, 0.5);
    CHECK_EQ(r.call[1].t_recv, 0);                 /* the server never received it */
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 0.0, 0.2);
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

static void test_fixture_f4_timeout_reply_blocked(void)   /* t3d: --no-reply, client timeout 100 ms. */
{
    struct run r;
    run_file(&r, "tests/fixtures/t3d.kev", 2895894, 2957336);
    CHECK_EQ(r.n, 2);
    CHECK_EQ(r.call[0].result, MS_STATUS);         /* ended by the server's MsgError, not "unblocked" */
    CHECK_EQ(r.call[1].result, MS_STATUS);
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 101.4, 0.5);   /* the client printed 101.4 ms */
    CHECK_NEAR(ms_between(r.call[1].t_send, r.call[1].t_end), 102.1, 0.5);
    CHECK(r.call[0].t_recv != 0);
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

static void test_fixture_f4_killed_client(void)  /* t3e: --work-ms 3000, client killed after 1 s. */
{
    struct run r;
    run_file(&r, "tests/fixtures/t3e.kev", 3047446, 3108888);
    CHECK_EQ(r.n, 1);
    CHECK_EQ(r.call[0].result, MS_REPLIED);        /* the client stayed blocked until the server replied */
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 3000.0, 30.0);
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

static void test_fixture_killed_server(void)     /* t3f: --work-ms 3000, server killed after 1 s */
{
    struct run r;
    run_file(&r, "tests/fixtures/t3f.kev", 3215382, 3276824);
    CHECK_EQ(r.n, 1);
    CHECK_EQ(r.call[0].result, MS_UNBLOCKED);      /* "call 1: no reply after 1001.8 ms (No such process)" */
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 1001.8, 2.0);
    CHECK(r.call[0].t_recv != 0);
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

/*
 * How much of a real trace does the tracker follow? All of it: in the five traces with no
 * dropped events, not one call is counted as partial.
 *
 * For t3a the numbers are checked against traceprinter: it has 554 REPLY_MESSAGE and 48
 * MSG_ERROR events. 3 of the replies are not calls: the process manager starting a new
 * program after an exec (sh becoming demo_client, sleep and slay). That leaves 599.
 *
 * The only calls that end with no reply are the two the demo made on purpose.
 */
static void test_fixture_every_call_is_followed(void)
{
    static const struct { const char *path; unsigned long long calls, unblocked; } f[] = {
        { "tests/fixtures/t3a.kev", 554 + 48 - 3, 0 },
        { "tests/fixtures/t3c.kev", 619, 1 },      /* the timeout while send-blocked */
        { "tests/fixtures/t3d.kev", 648, 0 },
        { "tests/fixtures/t3e.kev", 974, 0 },
        { "tests/fixtures/t3f.kev", 986, 1 },      /* the killed server */
    };
    for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
        struct run r;
        run_file(&r, f[i].path, 0, 0);
        const struct ms_counts *c = tracker_counts(r.tr);
        CHECK_EQ(c->partial, 0);
        CHECK_EQ(c->calls, f[i].calls);
        CHECK_EQ(r.unblocked, f[i].unblocked);
        CHECK_EQ(r.all, f[i].calls);
        CHECK_EQ(r.bad_times, 0);
        run_done(&r);
    }
}

/* ---------------------------------------------------------------- traces with the send events
 *
 * t9a to t9d were recorded with the entry and exit of the send calls on. The
 * times are what the demo client printed while each trace was recorded
 * (tests/fixtures/README.md). The error counts are traceprinter's.
 */

static void test_fixture_types_normal_calls(void)        /* t9a: demo_server --work-ms 50, 5 calls */
{
    static const double printed[5] = { 50.5, 51.3, 51.2, 51.0, 51.1 };
    struct run r;
    run_file(&r, "tests/fixtures/t9a.kev", 651286, 684056);
    CHECK_EQ(r.n, 5);
    for (int i = 0; i < 5 && i < r.n; i++) {
        CHECK_EQ(r.call[i].result, MS_REPLIED);
        CHECK_EQ(r.call[i].has_type, 1);
        CHECK_EQ(r.call[i].mtype, 0x200);          /* DEMO_MSG_TYPE: the demo's own message type */
        CHECK_EQ(r.call[i].has_code, 1);
        CHECK_EQ(r.call[i].err, 0);
        CHECK_NEAR(ms_between(r.call[i].t_send, r.call[i].t_end), printed[i], 0.3);
    }
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

static void test_fixture_types_timeout_send_blocked(void)   /* t9b: --busy-ms 300, client timeout 100 ms */
{
    struct run r;
    run_file(&r, "tests/fixtures/t9b.kev", 741398, 774168);
    CHECK_EQ(r.n, 3);
    CHECK_EQ(r.call[0].err, 0);
    CHECK_EQ(r.call[0].has_code, 1);
    CHECK_EQ(r.call[1].result, MS_UNBLOCKED);      /* "call 2: no reply after 101.1 ms (Connection timed out)" */
    CHECK_EQ(r.call[1].has_code, 1);
    CHECK_EQ(r.call[1].err, 260);                  /* ETIMEDOUT: the error the client printed */
    CHECK_EQ(r.call[1].t_recv, 0);
    CHECK_NEAR(ms_between(r.call[1].t_send, r.call[1].t_end), 101.1, 0.5);
    CHECK_EQ(r.call[2].err, 0);
    CHECK_EQ(r.call[2].has_code, 1);
    run_done(&r);
}

static void test_fixture_types_timeout_reply_blocked(void)  /* t9c: the two cases where a timeout does not free the client */
{
    struct run r;
    run_file(&r, "tests/fixtures/t9c.kev", 831510, 864280);   /* --work-ms 300: the reply comes late */
    CHECK_EQ(r.n, 2);
    CHECK_EQ(r.call[0].result, MS_REPLIED);
    CHECK_EQ(r.call[0].has_code, 1);
    CHECK_EQ(r.call[0].err, 0);                    /* "call 1: reply 1 after 300.6 ms": it worked */
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 300.6, 0.5);
    CHECK_EQ(r.call[1].err, 0);
    CHECK_NEAR(ms_between(r.call[1].t_send, r.call[1].t_end), 301.0, 0.5);
    run_done(&r);

    run_file(&r, "tests/fixtures/t9c.kev", 892950, 905240);   /* --no-reply: the server ends it with MsgError(ETIMEDOUT) */
    CHECK_EQ(r.n, 1);
    CHECK_EQ(r.call[0].result, MS_STATUS);         /* the server did answer... */
    CHECK_EQ(r.call[0].has_code, 1);
    CHECK_EQ(r.call[0].err, 260);                  /* ...with a failure: "no reply after 101.2 ms (Connection timed out)" */
    CHECK(r.call[0].t_recv != 0);
    CHECK_NEAR(ms_between(r.call[0].t_send, r.call[0].t_end), 101.2, 0.5);
    run_done(&r);
}

static void test_fixture_spawn_from_a_pipeline(void)     /* t9d: a spawn is not the end of a call */
{
    struct run r;
    run_file(&r, "tests/fixtures/t9d.kev", 0, 0);
    CHECK_EQ(r.spawns, 8);                         /* the shell's _PROC_SPAWN calls that got an answer */
    CHECK_EQ(r.spawns_not_ok, 0);                  /* each is shown as a call that worked... */
    CHECK_EQ(r.unblocked, 0);                      /* ...and none as a call that ended with no reply */
    CHECK_EQ(tracker_counts(r.tr)->partial, 0);    /* the late MsgError of a spawn is not a reply with no start */
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

/*
 * In all four traces: every call that has a type also has its result code, and nothing is
 * partial. The errors are checked against traceprinter: it counts 43, 44, 105 and 214 exits of
 * a send with an error. In t9d, 8 of the 214 are sends that never sent a message (errno 9, a
 * bad connection id): those are not calls.
 */
static void test_fixture_types_every_result_is_known(void)
{
    static const struct { const char *path; unsigned long long calls, typed, errors, never_sent; } f[] = {
        { "tests/fixtures/t9a.kev",  467,  319,  43, 0 },
        { "tests/fixtures/t9b.kev",  437,  289,  44, 0 },
        { "tests/fixtures/t9c.kev", 1291, 1144, 105, 0 },
        { "tests/fixtures/t9d.kev", 1443, 1297, 214 - 8, 8 },
    };
    for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
        struct run r;
        run_file(&r, f[i].path, 0, 0);
        const struct ms_counts *c = tracker_counts(r.tr);
        CHECK_EQ(c->partial, 0);
        CHECK_EQ(c->gaps, 0);
        CHECK_EQ(r.all, f[i].calls);
        CHECK_EQ(r.typed, f[i].typed);
        CHECK_EQ(r.coded, f[i].typed);             /* the same calls: an entry event and an exit event each */
        CHECK_EQ(r.typed_no_code, 0);
        CHECK_EQ(r.errors, f[i].errors);
        CHECK_EQ(c->never_sent, f[i].never_sent);
        CHECK_EQ(r.bad_times, 0);
        run_done(&r);
    }
}

static void test_fixture_gaps_reach_the_tracker(void)   /* t4 */
{
    struct run r;
    run_file(&r, "tests/fixtures/t4.kev", 0, 0);
    CHECK(tracker_counts(r.tr)->gaps >= 30);
    CHECK(tracker_counts(r.tr)->lost >= 2484);
    CHECK_EQ(r.bad_times, 0);
    run_done(&r);
}

/* A call's id, its parent and its top call are the same however the bytes arrive. */
struct idrun { struct tracker *tr; uint64_t sum, n, linked, last_id; int bad; };

static void idrun_call(const struct ms_call *c, void *user)
{
    struct idrun *r = user;
    r->n++;
    if (c->parent_id != 0) r->linked++;
    if (c->id == 0 || c->root_id == 0 || c->parent_id >= c->id || c->root_id > c->id) r->bad++;   /* a parent began before its child */
    if ((c->parent_id == 0) != (c->root_id == c->id)) r->bad++;
    if (c->id > r->last_id) r->last_id = c->id;
    r->sum = r->sum * 1099511628211ULL + c->id * 3 + c->parent_id * 5 + c->root_id * 7
           + (uint64_t)c->depth * 11 + (uint64_t)c->guess * 13 + (uint64_t)c->handed * 17 + (uint64_t)c->root_open * 19;
}

static void idrun_event(const struct ms_event *ev, void *user) { tracker_feed(((struct idrun *)user)->tr, ev); }

static void idrun_file(struct idrun *r, const char *path, size_t chunk)
{
    size_t len;
    unsigned char *data = load(path, &len);
    memset(r, 0, sizeof(*r));
    r->tr = tracker_new(idrun_call, r);
    struct decoder *d = decoder_new(idrun_event, r);
    int rc = data != NULL ? 0 : -1;
    for (size_t off = 0; off < len && rc == 0; off += chunk)
        rc = decoder_feed(d, data + off, len - off < chunk ? len - off : chunk);
    if (rc == 0) decoder_finish(d);
    tracker_flush(r->tr);
    decoder_free(d);
    tracker_free(r->tr);
    free(data);
}

static void test_ids_are_the_same_on_replay(void)
{
    struct idrun big, small;
    idrun_file(&big, "tests/fixtures/t9a.kev", 65536);
    idrun_file(&small, "tests/fixtures/t9a.kev", 4096);
    CHECK_EQ(big.n, 467);                         /* the calls of t9a, as before */
    CHECK_EQ(small.n, 467);
    CHECK_EQ(big.bad, 0);
    CHECK(big.last_id >= 467);                    /* every call got a number */
    CHECK(big.sum == small.sum);
    CHECK_EQ(big.linked, small.linked);
}

#define THREADS_AT_START_T9A 121L

/* The threads a trace starts with, and knots, on recorded traces. */
struct thrun { struct tracker *tr; long at_first_msg; unsigned long long events, looks, knots; size_t most_open; };

static void thrun_event(const struct ms_event *ev, void *user)
{
    struct thrun *r = user;
    if (r->at_first_msg < 0 && (ev->type == MS_SMSG || ev->type == MS_RMSG || ev->type == MS_REPLY || ev->type == MS_ERROR))
        r->at_first_msg = (long)tracker_threads(r->tr, 0);
    tracker_feed(r->tr, ev);
    if (++r->events % 200 == 0) {                 /* a look at "blocked now", as the views take it */
        struct ms_open o[256];
        size_t n = tracker_open(r->tr, o, 256);
        if (n > r->most_open) r->most_open = n;
        r->looks++;
        for (size_t i = 0; i < n && i < 256; i++) if (o[i].knot != 0) r->knots++;
    }
}

static void thrun_file(struct thrun *r, const char *path)
{
    size_t len;
    unsigned char *data = load(path, &len);
    memset(r, 0, sizeof(*r));
    r->at_first_msg = -1;
    r->tr = tracker_new(NULL, NULL);
    struct decoder *d = decoder_new(thrun_event, r);
    if (data != NULL && decoder_feed(d, data, len) == 0) decoder_finish(d);
    decoder_free(d);
    tracker_free(r->tr);
    free(data);
}

static void test_threads_are_listed_at_the_start(void)     /* a trace begins with the threads that exist */
{
    struct thrun r;
    thrun_file(&r, "tests/fixtures/t9a.kev");
    CHECK_EQ(r.at_first_msg, THREADS_AT_START_T9A);
}

static void test_no_knot_in_the_recorded_traces(void)      /* no trace here holds a deadlock, so none may be seen */
{
    static const char *const files[] = { "t3a", "t3c", "t3d", "t3e", "t3f", "t4", "t9a", "t9b", "t9c", "t9d", "t15a" };
    unsigned long long looks = 0;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char path[64];
        struct thrun r;
        snprintf(path, sizeof(path), "tests/fixtures/%s.kev", files[i]);
        thrun_file(&r, path);
        if (r.knots != 0) printf("    %s: %llu calls in a knot\n", files[i], r.knots);
        CHECK_EQ(r.knots, 0);
        CHECK(r.most_open > 0);                   /* the looks did see blocked calls */
        looks += r.looks;
    }
    CHECK(looks > 500);
}

/* ---------------------------------------------------------------- a chain and a deadlock, as recorded */

/* t15a and t15b: demo_client calls demo_relay, which calls demo_server. Keeps the calls
 * between demo programs, and looks for knots as msgscope does. */
struct chrun {
    struct tracker *tr;
    struct names   *names;
    struct ms_call  call[16];           /* calls where both sides are demo programs, as handed out */
    char            who[16][2][16];     /* their names then: client, server */
    int             n;
    unsigned long long events, knot_looks;
    size_t          knot_size;          /* calls in the knot, at the last look that saw one */
    size_t          knot_threads;       /* live threads of the servers in it, then */
    uint64_t        knot_first_ns, knot_last_ns;
};

static int is_demo(const struct names *nm, int pid)
{
    const char *n = names_get(nm, pid);
    return n != NULL && strncmp(n, "demo_", 5) == 0;
}

static void chrun_call(const struct ms_call *c, void *user)
{
    struct chrun *r = user;
    if (!is_demo(r->names, c->cpid) || !is_demo(r->names, c->spid)) return;
    if (r->n < 16) {
        r->call[r->n] = *c;
        snprintf(r->who[r->n][0], 16, "%s", names_get(r->names, c->cpid));
        snprintf(r->who[r->n][1], 16, "%s", names_get(r->names, c->spid));
    }
    r->n++;
}

static void chrun_event(const struct ms_event *ev, void *user)
{
    struct chrun *r = user;
    names_feed(r->names, ev);
    tracker_feed(r->tr, ev);
    if (++r->events % 200 != 0) return;
    struct ms_open o[256];
    size_t n = tracker_open(r->tr, o, 256), in_knot = 0, threads = 0;
    for (size_t i = 0; i < n && i < 256; i++) {
        if (o[i].knot == 0) continue;
        in_knot++;
        if (o[i].received) threads += tracker_threads(r->tr, o[i].spid);
    }
    if (in_knot == 0) return;
    if (r->knot_looks++ == 0) r->knot_first_ns = ev->t_ns;
    r->knot_last_ns = ev->t_ns;
    r->knot_size = in_knot;
    r->knot_threads = threads;
}

static void chrun_file(struct chrun *r, const char *path)
{
    size_t len;
    unsigned char *data = load(path, &len);
    memset(r, 0, sizeof(*r));
    r->names = names_new();
    r->tr = tracker_new(chrun_call, r);
    struct decoder *d = decoder_new(chrun_event, r);
    if (data != NULL && decoder_feed(d, data, len) == 0) decoder_finish(d);
    tracker_flush(r->tr);
    decoder_free(d);
    free(data);
}

static void chrun_done(struct chrun *r) { tracker_free(r->tr); names_free(r->names); }

static void test_fixture_chain_through_a_relay(void)   /* t15a: demo_server --work-ms 50, demo_relay --work-ms 10, 5 calls */
{
    static const double printed[5] = { 63.2, 66.1, 64.0, 65.5, 66.1 };   /* what demo_client printed, in ms */
    struct chrun r;
    chrun_file(&r, "tests/fixtures/t15a.kev");
    CHECK_EQ(r.n, 10);
    for (int i = 0; i < 5 && r.n == 10; i++) {
        const struct ms_call *in = &r.call[2 * i], *top = &r.call[2 * i + 1];   /* the call inside ends first */
        CHECK_STR(r.who[2 * i][0], "demo_relay");
        CHECK_STR(r.who[2 * i][1], "demo_server");
        CHECK_STR(r.who[2 * i + 1][0], "demo_client");
        CHECK_STR(r.who[2 * i + 1][1], "demo_relay");

        CHECK_EQ(top->parent_id, 0);              /* the client's call is a top call */
        CHECK_EQ(top->root_id, top->id);
        CHECK_EQ(top->depth, 0);
        CHECK_EQ(top->handed, 0);                 /* the relay's thread answered it itself */
        CHECK_EQ(in->parent_id, top->id);         /* and the relay's call was made inside it */
        CHECK_EQ(in->root_id, top->id);
        CHECK_EQ(in->depth, 1);
        CHECK_EQ(in->guess, 0);                   /* one thread, one message: a sure link */
        CHECK_EQ(in->root_open, 1);

        CHECK_NEAR(ms_between(top->t_send, top->t_end), printed[i], 0.3);
        CHECK(in->t_send >= top->t_recv && in->t_end <= top->t_end);
        double own = ms_between(top->t_send, top->t_end) - ms_between(in->t_send, in->t_end);
        CHECK_NEAR(own, 11.2, 1.0);               /* --work-ms 10 in the relay, and a tick of the target's clock */
        CHECK(in->has_type && in->mtype == 0x200 && in->has_code && in->err == 0);
    }
    CHECK_EQ(r.knot_looks, 0);                    /* a chain is not a deadlock */
    chrun_done(&r);
}

static void test_fixture_deadlock(void)          /* t15b: demo_server --call-back, 1 call; the server is slain 5 s later */
{
    struct chrun r;
    chrun_file(&r, "tests/fixtures/t15b.kev");

    /* While it lasted: three calls, and every thread of both servers in it. */
    CHECK(r.knot_looks > 10);
    CHECK_EQ(r.knot_size, 3);
    CHECK_EQ(r.knot_threads, 2);                  /* demo_relay and demo_server have one thread each: `pidin` said so */
    CHECK_NEAR(ms_between(r.knot_first_ns, r.knot_last_ns), 4950.0, 150.0);

    /* When the server was slain, the three calls ended, the innermost first. */
    CHECK_EQ(r.n, 3);
    if (r.n == 3) {
        const struct ms_call *back = &r.call[0], *mid = &r.call[1], *top = &r.call[2];
        CHECK_STR(r.who[0][0], "demo_server");    /* the call back to the relay, which nobody could take */
        CHECK_STR(r.who[0][1], "demo_relay");
        CHECK_EQ(back->t_recv, 0);
        CHECK_EQ(back->result, MS_UNBLOCKED);
        CHECK_EQ(back->err, 39);                  /* what the kernel logs for the send of a thread a signal ended */
        CHECK_STR(r.who[1][0], "demo_relay");
        CHECK_EQ(mid->result, MS_UNBLOCKED);
        CHECK_EQ(mid->err, 3);                    /* ESRCH: the server is gone */
        CHECK_STR(r.who[2][0], "demo_client");
        CHECK_EQ(top->result, MS_STATUS);         /* the relay passed the error on with MsgError() */
        CHECK_EQ(top->err, 3);

        CHECK_EQ(top->parent_id, 0);              /* one chain, three deep */
        CHECK_EQ(mid->parent_id, top->id);
        CHECK_EQ(back->parent_id, mid->id);
        CHECK_EQ(back->root_id, top->id);
        CHECK_EQ(back->depth, 2);
        CHECK_EQ(back->guess, 0);
        CHECK_NEAR(ms_between(top->t_send, top->t_end), 5009.1, 0.3);   /* the client printed 5009.1 ms */
    }
    chrun_done(&r);
}

int main(void)
{
    RUN(test_decoder_header);
    RUN(test_decoder_counts);
    RUN(test_decoder_time_order);
    RUN(test_decoder_chunks);
    RUN(test_decoder_emits_before_the_end);
    RUN(test_decoder_gap);
    RUN(test_decoder_unknown_version);
    RUN(test_decoder_not_a_trace);
    RUN(test_decoder_cut_short);
    RUN(test_decoder_send_entry);
    RUN(test_decoder_send_exit_ok);
    RUN(test_decoder_send_exit_error);
    RUN(test_decoder_other_kernel_calls_are_skipped);
    RUN(test_decoder_unknown_shape_gives_no_event);
    RUN(test_decoder_send_counts);
    RUN(test_fixture_normal_calls);
    RUN(test_fixture_timeout_send_blocked);
    RUN(test_fixture_f4_timeout_reply_blocked);
    RUN(test_fixture_f4_killed_client);
    RUN(test_fixture_killed_server);
    RUN(test_fixture_every_call_is_followed);
    RUN(test_fixture_types_normal_calls);
    RUN(test_fixture_types_timeout_send_blocked);
    RUN(test_fixture_types_timeout_reply_blocked);
    RUN(test_fixture_spawn_from_a_pipeline);
    RUN(test_fixture_types_every_result_is_known);
    RUN(test_fixture_gaps_reach_the_tracker);
    RUN(test_ids_are_the_same_on_replay);
    RUN(test_threads_are_listed_at_the_start);
    RUN(test_no_knot_in_the_recorded_traces);
    RUN(test_fixture_chain_through_a_relay);
    RUN(test_fixture_deadlock);
    return T_DONE("test_decoder");
}
