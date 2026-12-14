/*
 * Tests for what a device sends to the fleet server: the text buffer, the
 * JSON line of a call, the summaries, the batch and the calls sent in full.
 *
 * Runs on any machine, from the top of the repo: make host-test
 */
#include "t.h"
#include "t_json.h"
#include "../src/agg.h"
#include "../src/batch.h"
#include "../src/buf.h"
#include "../src/fmt.h"
#include "../src/notable.h"
#include "../src/view.h"

#include <stdlib.h>

#define MS(x)  ((uint64_t)((x) * 1000000.0))
#define SEC(x) ((uint64_t)((x) * 1000000000.0))

enum { C = 2502680, S = 2441238, C2 = 2805784, S2 = 143370, SELF = 7001 };

static const struct ms_trace_info INFO = { 2, 1, 3553914434ULL, 2, 23 * 3600 + 55 * 60 + 9, "8.0.0", "x86pc" };

static struct names *demo_names(void)
{
    struct names *n = names_new();
    names_set(n, C, "./demo_client");
    names_set(n, S, "./demo_server");
    names_set(n, C2, "/proc/boot/sh");
    names_set(n, S2, "/system/bin/pipe");
    names_set(n, SELF, "/tmp/msgscope");
    return n;
}

/* A call from demo_client to demo_server that ended at 2674.812 s after boot. */
static struct ms_call a_call(double wait_ms, double service_ms, enum ms_result result)
{
    struct ms_call c;
    memset(&c, 0, sizeof(c));
    c.cpid = C; c.ctid = 1; c.spid = S; c.stid = 1;
    c.t_end = SEC(2674.812);
    c.t_send = c.t_end - MS(wait_ms + service_ms);
    c.t_recv = c.t_send + MS(wait_ms);
    c.result = result;
    return c;
}
static struct ms_call typed(struct ms_call c, unsigned mtype, unsigned msub) { c.has_type = 1; c.mtype = mtype; c.msub = msub; return c; }
static struct ms_call coded(struct ms_call c, int err, int64_t status) { c.has_code = 1; c.err = err; c.status = status; return c; }

/* ---- small helpers to look into a batch's text */

static int count_lines(const char *text, const char *prefix)   /* lines that start with prefix; "" counts all */
{
    int n = 0;
    size_t pl = strlen(prefix);
    for (const char *p = text; p != NULL && *p != '\0'; ) {
        if (strncmp(p, prefix, pl) == 0) n++;
        p = strchr(p, '\n');
        if (p != NULL) p++;
    }
    return n;
}

/* A copy of line number `no` (0 is the first) that starts with prefix, without its newline. */
static const char *nth_line(const char *text, const char *prefix, int no)
{
    static char out[4096];
    size_t pl = strlen(prefix);
    out[0] = '\0';
    for (const char *p = text; p != NULL && *p != '\0'; ) {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        if (strncmp(p, prefix, pl) == 0 && no-- == 0) {
            if (len >= sizeof(out)) len = sizeof(out) - 1;
            memcpy(out, p, len);
            out[len] = '\0';
            return out;
        }
        p = nl != NULL ? nl + 1 : NULL;
    }
    return out;
}

static int every_line_is_json(const char *text)
{
    int bad = 0;
    for (int i = 0, n = count_lines(text, ""); i < n; i++)
        if (!is_json(nth_line(text, "", i))) { if (bad++ < 3) printf("    not JSON: %.100s\n", nth_line(text, "", i)); }
    return bad == 0;
}

/* The number after "key": in a JSON line. */
static unsigned long long num_of(const char *line, const char *key)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(line, pat);
    return p != NULL ? strtoull(p + strlen(pat), NULL, 10) : 0;
}

/* Adds up "n" over every sum row of a batch. */
static unsigned long long calls_in_sum_rows(const char *text)
{
    unsigned long long total = 0;
    for (int i = 0, n = count_lines(text, "{\"k\":\"sum\""); i < n; i++)
        total += num_of(nth_line(text, "{\"k\":\"sum\"", i), "n");
    return total;
}

/* ---------------------------------------------------------------- the text buffer */

static void test_buf_grows(void)
{
    struct buf b;
    buf_init(&b);
    CHECK_STR(buf_text(&b), "");
    for (int i = 0; i < 1000; i++) buf_printf(&b, "%d,", i);
    CHECK(buf_ok(&b));
    CHECK_EQ(b.len, 10 * 2 + 90 * 3 + 900 * 4);
    CHECK(strncmp(buf_text(&b), "0,1,2,", 6) == 0);
    CHECK(b.len >= 8 && strcmp(buf_text(&b) + b.len - 8, "998,999,") == 0);
    buf_puts(&b, "end");
    buf_append(&b, "XYZ", 2);
    CHECK(b.len >= 5 && strcmp(buf_text(&b) + b.len - 5, "endXY") == 0);

    size_t len = 0;
    char *t = buf_take(&b, &len);
    CHECK(t != NULL);
    CHECK_EQ(len, 3895);
    if (t != NULL) CHECK_EQ(strlen(t), 3895);
    CHECK_EQ(b.len, 0);                           /* the text is the caller's now */
    CHECK_STR(buf_text(&b), "");
    free(t);

    buf_printf(&b, "again %s", "ok");             /* and the buffer can be used again */
    CHECK_STR(buf_text(&b), "again ok");
    buf_reset(&b);
    CHECK_EQ(b.len, 0);
    CHECK_STR(buf_text(&b), "");
    buf_free(&b);
    buf_free(&b);                                 /* twice is fine */
}

static void test_buf_json_string_escapes(void)   /* edge case: a name with a quote or a backslash in it */
{
    struct buf b;
    buf_init(&b);
    buf_json_string(&b, "we\"ird\\na\tme\x01\n");
    CHECK_STR(buf_text(&b), "\"we\\\"ird\\\\na\\tme\\u0001\\n\"");
    CHECK(is_json(buf_text(&b)));
    buf_reset(&b);
    buf_json_string(&b, NULL);                    /* not known: null, not "" */
    CHECK_STR(buf_text(&b), "null");
    buf_reset(&b);
    buf_json_string(&b, "");
    CHECK_STR(buf_text(&b), "\"\"");
    buf_reset(&b);
    buf_json_string(&b, "caf\xc3\xa9");            /* UTF-8 goes through as it is */
    CHECK_STR(buf_text(&b), "\"caf\xc3\xa9\"");
    buf_free(&b);
}

static void test_buf_out_of_memory_is_safe(void) /* a limit stands in for memory running out */
{
    struct buf b;
    buf_init(&b);
    buf_set_limit(&b, 64);
    for (int i = 0; i < 100; i++) buf_puts(&b, "0123456789");
    CHECK(!buf_ok(&b));
    CHECK(b.len < 64);
    CHECK_EQ(strlen(buf_text(&b)), b.len);        /* still a proper string */
    buf_printf(&b, "%s", "more");                 /* later writes do nothing, and do not crash */
    buf_json_string(&b, "more");
    buf_append(&b, "more", 4);
    CHECK(b.len < 64);
    size_t len = 99;
    CHECK(buf_take(&b, &len) == NULL);            /* a text with a hole in it is never handed out */
    CHECK_EQ(len, 0);

    buf_reset(&b);                                /* a fresh start */
    CHECK(buf_ok(&b));
    buf_puts(&b, "fits");
    CHECK_STR(buf_text(&b), "fits");
    buf_free(&b);
}

/* ---------------------------------------------------------------- the JSON line of a call */

static void test_call_json_is_the_json_view_line(void)
{
    struct names *n = demo_names();
    struct ms_call c = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);
    c.spid = S2; c.stid = 5;

    char *view = NULL; size_t vlen = 0;
    FILE *f = open_memstream(&view, &vlen);
    view_json_call(f, &c, n, &INFO);
    fclose(f);

    struct buf b;
    buf_init(&b);
    call_json(&b, &c, n, &INFO, 0);
    buf_puts(&b, "\n");
    CHECK_STR(buf_text(&b), view);                /* the same bytes, wherever the line is built */
    CHECK(strncmp(view, "{\"t\":\"00:39:43.812\",\"end_us\":2674812000,", 40) == 0);

    /* as a line of a batch: "k" in front, and the words the lines view prints at the end */
    char want[1024];
    size_t body = vlen >= 2 ? vlen - 2 : 0;       /* the view's line without its "}\n" */
    snprintf(want, sizeof(want), "{\"k\":\"call\",%.*s,\"show_type\":\"write\",\"show_result\":\"ok\"}", (int)(body - 1), view + 1);
    buf_reset(&b);
    call_json(&b, &c, n, &INFO, 1);
    CHECK_STR(buf_text(&b), want);
    CHECK(is_json(buf_text(&b)));

    struct ms_call to = coded(typed(a_call(0, 101.8, MS_UNBLOCKED), 0x200, 0), 260, 0);
    to.t_recv = 0; to.stid = 0;
    buf_reset(&b);
    call_json(&b, &to, n, &INFO, 1);
    CHECK(strstr(buf_text(&b), ",\"show_type\":\"0x200\",\"show_result\":\"ETIMEDOUT\"}") != NULL);
    CHECK(is_json(buf_text(&b)));
    buf_free(&b);
    free(view);
    names_free(n);
}

/* ---------------------------------------------------------------- the summaries */

static void test_agg_take_resets(void)
{
    struct agg *a = agg_new();
    const struct agg_row *r = NULL;
    agg_add(a, "demo_client", "pipe", "write", "ok", 1000);
    agg_add(a, "demo_client", "pipe", "write", "ok", 3000);
    agg_add(a, "demo_client", "pipe", "write", "ENOENT", 500);     /* another result: another row */
    agg_add(a, "sh", "pipe", "read", "ok", 7);

    CHECK_EQ(agg_take(a, &r), 3);
    if (r != NULL) {
        CHECK_STR(r[0].client, "demo_client");
        CHECK_STR(r[0].server, "pipe");
        CHECK_STR(r[0].type, "write");
        CHECK_STR(r[0].result, "ok");
        CHECK_EQ(r[0].n, 2);
        CHECK_EQ(r[0].total_ns, 4000);
        CHECK_EQ(r[0].max_ns, 3000);
        CHECK_STR(r[1].result, "ENOENT");
        CHECK_EQ(r[1].n, 1);
        CHECK_STR(r[2].client, "sh");
        CHECK_EQ(r[2].max_ns, 7);
    }
    CHECK_EQ(agg_calls_in_other(a), 0);

    agg_add(a, "demo_client", "pipe", "write", "ok", 9);           /* the next interval starts empty */
    CHECK_EQ(agg_take(a, &r), 1);
    if (r != NULL) { CHECK_EQ(r[0].n, 1); CHECK_EQ(r[0].total_ns, 9); }

    CHECK_EQ(agg_take(a, &r), 0);                                  /* an interval with no calls */

    /* a name longer than a row holds is cut, not written past the row */
    agg_add(a, "a_program_with_a_very_long_name_that_goes_on_and_on_and_on", "s", "read", "ok", 1);
    CHECK_EQ(agg_take(a, &r), 1);
    if (r != NULL) CHECK(strlen(r[0].client) < 48 && strncmp(r[0].client, "a_program_with_a_very_long", 26) == 0);
    agg_free(a);
}

static void test_agg_row_cap(void)               /* edge case: a device with thousands of different callers */
{
    struct agg *a = agg_new();
    const struct agg_row *r = NULL;
    char name[32];
    for (int i = 0; i < 1500; i++) {
        snprintf(name, sizeof(name), "client%d", i);
        agg_add(a, name, "server", "read", "ok", 1000);
    }
    agg_add(a, "client0", "server", "read", "ok", 5000);           /* a row that exists still counts as itself */
    agg_add(a, "client1499", "server", "read", "ok", 9000);        /* one that got no row goes to (other) */

    size_t n = agg_take(a, &r);
    CHECK_EQ(n, AGG_MAX_ROWS + 1);
    uint64_t total = 0;
    for (size_t i = 0; i < n && r != NULL; i++) total += r[i].n;
    CHECK_EQ(total, 1502);                                         /* no call is lost to the limit */
    if (r != NULL && n == AGG_MAX_ROWS + 1) {
        CHECK_EQ(r[0].n, 2);
        CHECK_EQ(r[0].max_ns, 5000);
        CHECK_STR(r[n - 1].client, AGG_OTHER);
        CHECK_STR(r[n - 1].server, AGG_OTHER);
        CHECK_EQ(r[n - 1].n, 501);
        CHECK_EQ(r[n - 1].max_ns, 9000);
    }
    CHECK_EQ(agg_calls_in_other(a), 501);

    agg_add(a, "client7", "server", "read", "ok", 1);
    CHECK_EQ(agg_take(a, &r), 1);
    CHECK_EQ(agg_calls_in_other(a), 0);
    agg_free(a);
}

/* ---- a recorded trace through the decoder and the tracker */

struct replay {
    struct tracker *tr;
    struct names   *nm;
    struct decoder *d;
    void          (*on_call)(struct replay *r, const struct ms_call *c);
    void          (*on_event)(struct replay *r, const struct ms_event *ev);
    void           *user;
};

static void replay_call(const struct ms_call *c, void *user)   { struct replay *r = user; r->on_call(r, c); }
static void replay_event(const struct ms_event *ev, void *user)
{
    struct replay *r = user;
    names_feed(r->nm, ev);
    tracker_feed(r->tr, ev);
    if (r->on_event != NULL) r->on_event(r, ev);
}

/* Feeds the file in chunks of `chunk` bytes. The caller frees the tracker and the names with replay_done(). */
static void replay_file(struct replay *r, const char *path, size_t chunk)
{
    static unsigned char buf[65536];
    r->nm = names_new();
    r->tr = tracker_new(replay_call, r);
    r->d = decoder_new(replay_event, r);
    FILE *in = fopen(path, "rb");
    CHECK(in != NULL);
    if (in != NULL) {
        size_t got;
        if (chunk > sizeof(buf)) chunk = sizeof(buf);
        while ((got = fread(buf, 1, chunk, in)) > 0) decoder_feed(r->d, buf, got);
        decoder_finish(r->d);
        tracker_flush(r->tr);
        fclose(in);
    }
}
static void replay_done(struct replay *r) { decoder_free(r->d); tracker_free(r->tr); names_free(r->nm); }

struct agg_run { struct agg *a; uint64_t start, total, demo_ok, failed; int takes; };

static void agg_run_take(struct agg_run *g)
{
    const struct agg_row *r = NULL;
    size_t n = agg_take(g->a, &r);
    g->takes++;
    for (size_t i = 0; i < n; i++) {
        g->total += r[i].n;
        if (strcmp(r[i].client, "demo_client") == 0 && strcmp(r[i].server, "demo_server") == 0 &&
            strcmp(r[i].type, "0x200") == 0 && strcmp(r[i].result, "ok") == 0) g->demo_ok += r[i].n;
        if (r[i].result[0] == 'E') g->failed += r[i].n;
    }
}
static void agg_run_call(struct replay *r, const struct ms_call *c)
{
    struct agg_run *g = r->user;
    char cn[40], sn[40], ty[32], res[32];
    fmt_name(cn, sizeof(cn), r->nm, c->cpid);
    fmt_name(sn, sizeof(sn), r->nm, c->spid);
    fmt_type(ty, sizeof(ty), c);
    fmt_outcome(res, sizeof(res), c);
    agg_add(g->a, cn, sn, ty, res, c->t_end - c->t_send);
}
static void agg_run_event(struct replay *r, const struct ms_event *ev)
{
    struct agg_run *g = r->user;
    if (g->start == 0) g->start = ev->t_ns;
    if (ev->t_ns - g->start >= SEC(1)) { agg_run_take(g); g->start = ev->t_ns; }   /* an interval of one second */
}

static void test_agg_rows_add_up(void)           /* t9a: every call is in exactly one row of one interval */
{
    struct agg_run g;
    memset(&g, 0, sizeof(g));
    g.a = agg_new();
    struct replay r = { NULL, NULL, NULL, agg_run_call, agg_run_event, &g };
    replay_file(&r, "tests/fixtures/t9a.kev", 65536);
    agg_run_take(&g);                              /* the last, unfinished interval */

    CHECK_EQ(g.total, 467);                        /* the calls msgscope shows for this trace */
    CHECK(g.takes >= 4);                           /* the trace is 4 seconds long */
    CHECK_EQ(g.demo_ok, 5);                        /* the demo client's five calls */
    CHECK_EQ(g.failed, 43);                        /* the failed calls traceprinter counts */
    replay_done(&r);
    agg_free(g.a);
}

/* ---------------------------------------------------------------- the calls sent in full */

static void test_notable_slow(void)              /* slow is 10 ms or more */
{
    struct notable *n = notable_new(MS(10));
    struct ms_call fast = a_call(1.0, 8.9, MS_REPLIED), edge = a_call(1.0, 9.0, MS_REPLIED), slow = a_call(2.0, 50.0, MS_REPLIED);
    CHECK_EQ(notable_wants(n, &fast, 0), 0);
    CHECK_EQ(notable_wants(n, &edge, 0), 1);
    CHECK_EQ(notable_wants(n, &slow, 0), 1);
    notable_free(n);
}

static void test_notable_no_reply(void)          /* a call with no reply is sent, however short */
{
    struct notable *n = notable_new(MS(10));
    struct ms_call gone = a_call(0, 1.0, MS_UNBLOCKED);
    gone.t_recv = 0;
    CHECK_EQ(notable_wants(n, &gone, 0), 1);
    struct ms_call with_code = coded(gone, 260, 0);
    CHECK_EQ(notable_wants(n, &with_code, 0), 1);
    notable_free(n);
}

static void test_notable_fast_error_is_not_sent(void)   /* other errors are only counted. ENOENT is normal. */
{
    struct notable *n = notable_new(MS(10));
    struct ms_call noent = coded(typed(a_call(0.001, 0.002, MS_STATUS), 0x100, 2), 2, 0);
    struct ms_call ok = coded(a_call(0.001, 0.002, MS_REPLIED), 0, 64);
    struct ms_call old_status = a_call(0.001, 0.002, MS_STATUS);      /* no exit event: "status" */
    CHECK_EQ(notable_wants(n, &noent, 0), 0);
    CHECK_EQ(notable_wants(n, &ok, 0), 0);
    CHECK_EQ(notable_wants(n, &old_status, 0), 0);
    notable_free(n);
}

static void keep_numbered(struct notable *n, int i, double total_ms, int tail)
{
    struct ms_call c = a_call(0.0, total_ms, MS_REPLIED);
    c.t_end = SEC(100) + MS(i);                    /* they end one after the other */
    c.t_send = c.t_end - MS(total_ms);
    c.t_recv = c.t_send;
    char line[32];
    int len = snprintf(line, sizeof(line), "L%d", i);
    notable_keep(n, &c, line, (size_t)len, tail);
}

static void test_notable_cap_keeps_the_slowest(void)
{
    struct notable *n = notable_new(MS(10));
    const char *const *lines = NULL;
    uint64_t left = 99;

    for (int i = 0; i < 250; i++) keep_numbered(n, i, 10.0 + i, 0);   /* each slower than the one before */
    CHECK_EQ(notable_take(n, &lines, &left), NOTABLE_MAX);
    CHECK_EQ(left, 50);
    if (lines != NULL) {
        CHECK_STR(lines[0], "L50");                /* the 50 fastest went; the rest are in the order they ended */
        CHECK_STR(lines[1], "L51");
        CHECK_STR(lines[NOTABLE_MAX - 1], "L249");
    }

    for (int i = 0; i < 250; i++) keep_numbered(n, i, 300.0 - i, 0);  /* each faster than the one before */
    CHECK_EQ(notable_take(n, &lines, &left), NOTABLE_MAX);
    CHECK_EQ(left, 50);
    if (lines != NULL) {
        CHECK_STR(lines[0], "L0");
        CHECK_STR(lines[NOTABLE_MAX - 1], "L199");
    }

    keep_numbered(n, 7, 20.0, 0);                  /* the next interval starts empty */
    CHECK_EQ(notable_take(n, &lines, &left), 1);
    CHECK_EQ(left, 0);
    if (lines != NULL) CHECK_STR(lines[0], "L7");
    CHECK_EQ(notable_take(n, &lines, &left), 0);
    notable_free(n);
}

static void test_notable_tail_keeps_all(void)    /* during a live tail every call is sent */
{
    struct notable *n = notable_new(MS(10));
    const char *const *lines = NULL;
    uint64_t left = 0;
    struct ms_call fast = coded(a_call(0.001, 0.002, MS_REPLIED), 0, 0);
    CHECK_EQ(notable_wants(n, &fast, 0), 0);
    CHECK_EQ(notable_wants(n, &fast, 1), 1);

    for (int i = 0; i < NOTABLE_TAIL_MAX + 100; i++) keep_numbered(n, i, 0.001, 1);
    CHECK_EQ(notable_take(n, &lines, &left), NOTABLE_TAIL_MAX);
    CHECK_EQ(left, 100);
    if (lines != NULL) {
        CHECK_STR(lines[0], "L0");                 /* a tail keeps the first ones: nothing says one is worth more */
        CHECK_STR(lines[NOTABLE_TAIL_MAX - 1], "L1999");
    }
    notable_free(n);
}

/* ---------------------------------------------------------------- the batch */

static void feed(struct tracker *tr, enum ms_ev type, double t_ms, int cpu, int pid, int tid, int64_t rcvid, uint32_t dropped)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = type; e.t_ns = MS(t_ms); e.cpu = cpu; e.pid = pid; e.tid = tid; e.rcvid = rcvid; e.dropped = dropped;
    tracker_feed(tr, &e);
}

static void test_batch_hello_line(void)
{
    struct names *n = demo_names();
    struct tracker *tr = tracker_new(NULL, NULL);
    feed(tr, MS_GAP, 1.0, 0, 0, 0, 0, 3);                       /* 3 lost events */
    feed(tr, MS_RUNNING, 2.0, 0, S, 1, 0, 0);
    feed(tr, MS_REPLY, 3.0, 0, C, 1, 0, 0);                     /* a reply with no start: 1 partial */

    struct batch *b = batch_new("car-2", "6751a3f2-00000a1c", 10, MS(10));
    CHECK_EQ(batch_seq(b), 0);
    CHECK_EQ(batch_due(b, SEC(100)), 0);                        /* the first look only starts the clock */
    CHECK_EQ(batch_due(b, SEC(109.9)), 0);
    CHECK_EQ(batch_due(b, SEC(110)), 1);                        /* 10 seconds of trace time are over */

    struct batch_src src = { tr, n, &INFO, NULL, 2, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(110), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK_STR(t,
            "{\"k\":\"hello\",\"v\":1,\"device\":\"car-2\",\"run\":\"6751a3f2-00000a1c\",\"seq\":1,"
            "\"from_us\":100000000,\"to_us\":110000000,\"release\":\"8.0.0\",\"machine\":\"x86pc\","
            "\"lost\":3,\"partial\":1,\"dropped_batches\":2,\"calls_in_other\":0,\"calls_left_out\":0,\"slow_us\":10000,\"tail\":false}\n");
        CHECK_EQ(len, strlen(t));
    }
    free(t);
    CHECK_EQ(batch_seq(b), 1);
    CHECK_EQ(batch_due(b, SEC(115)), 0);                        /* the next interval started at 110 */
    CHECK_EQ(batch_due(b, SEC(120)), 1);

    struct batch_src bare = { NULL, NULL, NULL, NULL, 0, NULL };      /* nothing known: still a proper line */
    t = batch_build(b, SEC(120), &bare, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK_STR(t,
            "{\"k\":\"hello\",\"v\":1,\"device\":\"car-2\",\"run\":\"6751a3f2-00000a1c\",\"seq\":2,"
            "\"from_us\":110000000,\"to_us\":120000000,\"release\":null,\"machine\":null,"
            "\"lost\":0,\"partial\":0,\"dropped_batches\":0,\"calls_in_other\":0,\"calls_left_out\":0,\"slow_us\":10000,\"tail\":false}\n");
    }
    free(t);
    batch_free(b);

    b = batch_new("my \"car\"", "r", 10, MS(10));               /* a name with a quote in it */
    batch_due(b, SEC(1));
    t = batch_build(b, SEC(11), &bare, &len);
    CHECK(t != NULL && strstr(t, "\"device\":\"my \\\"car\\\"\"") != NULL);
    CHECK(t != NULL && every_line_is_json(t));
    free(t);
    batch_free(b);
    tracker_free(tr);
    names_free(n);
}

static void test_batch_is_json_lines(void)
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(2670));

    struct ms_call slow = coded(typed(a_call(2.0, 50.0, MS_REPLIED), 0x200, 0), 0, 0);       /* 52 ms: sent in full */
    struct ms_call wr = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);     /* 97 us: only counted */
    wr.spid = S2; wr.stid = 5;
    struct ms_call noent = coded(typed(a_call(0.001, 0.002, MS_STATUS), 0x100, 2), 2, 0);    /* a fast error: only counted */
    noent.cpid = C2; noent.spid = S2;
    struct ms_call gone = coded(typed(a_call(0, 101.8, MS_UNBLOCKED), 0x200, 0), 260, 0);    /* no reply: sent in full */
    gone.t_recv = 0; gone.stid = 0;

    batch_add_call(b, &slow, n, &INFO);
    batch_add_call(b, &wr, n, &INFO);
    batch_add_call(b, &wr, n, &INFO);
    batch_add_call(b, &wr, n, &INFO);
    batch_add_call(b, &noent, n, &INFO);
    batch_add_call(b, &gone, n, &INFO);

    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(2680), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(len > 0 && t[len - 1] == '\n');                   /* every line is ended */
        CHECK(every_line_is_json(t));
        CHECK(strncmp(t, "{\"k\":\"hello\",", 13) == 0);        /* the hello line is the first */
        CHECK_EQ(count_lines(t, "{\"k\":\"hello\""), 1);
        CHECK_EQ(count_lines(t, "{\"k\":\"sum\""), 4);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 2);
        CHECK_EQ(count_lines(t, "{\"k\":\"open\""), 0);
        CHECK_EQ(count_lines(t, ""), 7);
        CHECK_STR(nth_line(t, "{\"k\":\"sum\"", 0),
            "{\"k\":\"sum\",\"client\":\"demo_client\",\"server\":\"demo_server\",\"type\":\"0x200\",\"result\":\"ok\",\"n\":1,\"total_us\":52000,\"max_us\":52000}");
        CHECK_STR(nth_line(t, "{\"k\":\"sum\"", 1),
            "{\"k\":\"sum\",\"client\":\"demo_client\",\"server\":\"pipe\",\"type\":\"write\",\"result\":\"ok\",\"n\":3,\"total_us\":291,\"max_us\":97}");
        CHECK_STR(nth_line(t, "{\"k\":\"sum\"", 2),
            "{\"k\":\"sum\",\"client\":\"sh\",\"server\":\"pipe\",\"type\":\"open\",\"result\":\"ENOENT\",\"n\":1,\"total_us\":3,\"max_us\":3}");
        CHECK_STR(nth_line(t, "{\"k\":\"sum\"", 3),
            "{\"k\":\"sum\",\"client\":\"demo_client\",\"server\":\"demo_server\",\"type\":\"0x200\",\"result\":\"ETIMEDOUT\",\"n\":1,\"total_us\":101800,\"max_us\":101800}");
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 0), "\"total_us\":52000,") != NULL);
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 0), ",\"show_type\":\"0x200\",\"show_result\":\"ok\"}") != NULL);
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 1), ",\"show_type\":\"0x200\",\"show_result\":\"ETIMEDOUT\"}") != NULL);
        CHECK_EQ(calls_in_sum_rows(t), 6);                      /* every call is in the summary, sent in full or not */
    }
    free(t);

    t = batch_build(b, SEC(2690), &src, &len);                  /* an interval with no calls: the device still says it is there */
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK_EQ(count_lines(t, ""), 1);
        CHECK(strstr(t, "\"seq\":2,") != NULL);
    }
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_open_rows(void)           /* the calls that are blocked right now */
{
    struct names *n = demo_names();
    struct tracker *tr = tracker_new(NULL, NULL);
    feed(tr, MS_RUNNING, 0.5, 0, C, 1, 0, 0);
    feed(tr, MS_SMSG, 1.0, 0, S, 0, 1, 0);                      /* demo_client sends to demo_server at 1 ms... */
    feed(tr, MS_BLOCKED, 1.1, 0, C, 1, 0, 0);
    feed(tr, MS_RUNNING, 1.2, 0, S, 1, 0, 0);
    feed(tr, MS_RMSG, 3.0, 0, S, 0, 1, 0);                      /* ...and the server has taken the message */
    feed(tr, MS_RUNNING, 4.0, 1, SELF, 1, 0, 0);
    feed(tr, MS_SMSG, 5.0, 1, S2, 0, 9, 0);                     /* msgscope's own call: never reported */
    feed(tr, MS_BLOCKED, 5.1, 1, SELF, 1, 0, 0);
    feed(tr, MS_RUNNING, 94.0, 1, C2, 1, 0, 0);
    feed(tr, MS_SMSG, 95.0, 1, S2, 0, 4, 0);                    /* sh sends to pipe at 95 ms: open for 5 ms only */
    feed(tr, MS_BLOCKED, 95.1, 1, C2, 1, 0, 0);

    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, MS(0.5));
    struct filter self = { SELF, 0, 0, NULL, 0 };
    struct batch_src src = { tr, n, &INFO, &self, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, MS(100), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK_EQ(count_lines(t, "{\"k\":\"open\""), 1);          /* only the one open for longer than the slow limit */
        CHECK_STR(nth_line(t, "{\"k\":\"open\"", 0),
            "{\"k\":\"open\",\"client\":\"demo_client\",\"ctid\":1,\"server\":\"demo_server\",\"age_us\":99000,\"received\":true,"
            "\"id\":1,\"parent\":null,\"root\":1,\"stid\":1,\"deadlock\":0}");
        CHECK(every_line_is_json(t));
    }
    free(t);
    batch_free(b);
    tracker_free(tr);
    names_free(n);
}

/* ---- a recorded trace, cut into batches by its own clock */

struct batch_run { struct batch *b; char *text[64]; int n; uint64_t last; };

static void batch_run_call(struct replay *r, const struct ms_call *c)
{
    struct batch_run *g = r->user;
    batch_add_call(g->b, c, r->nm, decoder_info(r->d));
}
static void batch_run_cut(struct replay *r, uint64_t now)
{
    struct batch_run *g = r->user;
    struct batch_src src = { r->tr, r->nm, decoder_info(r->d), NULL, 0, NULL };
    size_t len;
    char *t = batch_build(g->b, now, &src, &len);
    if (g->n < 64) g->text[g->n] = t; else free(t);
    g->n++;
}
static void batch_run_event(struct replay *r, const struct ms_event *ev)
{
    struct batch_run *g = r->user;
    g->last = ev->t_ns;
    if (batch_due(g->b, ev->t_ns)) batch_run_cut(r, ev->t_ns);
}

static void batch_run_file(struct batch_run *g, const char *path, size_t chunk)
{
    memset(g, 0, sizeof(*g));
    g->b = batch_new("replay", "r1", 1, MS(10));                /* one second per batch */
    struct replay r = { NULL, NULL, NULL, batch_run_call, batch_run_event, g };
    replay_file(&r, path, chunk);
    batch_run_cut(&r, g->last);                                 /* the last, unfinished interval */
    replay_done(&r);
}
static void batch_run_done(struct batch_run *g)
{
    for (int i = 0; i < g->n && i < 64; i++) free(g->text[i]);
    batch_free(g->b);
}

static void test_batch_intervals_follow_the_trace_clock(void)   /* edge case: a recorded trace is replayed with --push */
{
    struct batch_run a, b;
    batch_run_file(&a, "tests/fixtures/t9a.kev", 65536);
    batch_run_file(&b, "tests/fixtures/t9a.kev", 4099);         /* the same file, read in other pieces */

    CHECK(a.n >= 4 && a.n <= 6);                                /* a 4-second trace, one second per batch */
    CHECK_EQ(a.n, b.n);                                         /* how the bytes arrive does not move a boundary */
    unsigned long long calls = 0, sent_in_full = 0, prev_to = 0;
    for (int i = 0; i < a.n && i < 64; i++) {
        CHECK(a.text[i] != NULL && b.text[i] != NULL);
        if (a.text[i] == NULL || b.text[i] == NULL) continue;
        CHECK(strcmp(a.text[i], b.text[i]) == 0);               /* the same batches, byte for byte */
        CHECK(every_line_is_json(a.text[i]));
        const char *hello = nth_line(a.text[i], "{\"k\":\"hello\"", 0);
        CHECK_EQ(num_of(hello, "seq"), (unsigned long long)i + 1);
        if (i > 0) CHECK_EQ(num_of(hello, "from_us"), prev_to); /* no time between two batches */
        CHECK(num_of(hello, "to_us") >= num_of(hello, "from_us"));
        prev_to = num_of(hello, "to_us");
        calls += calls_in_sum_rows(a.text[i]);
        sent_in_full += (unsigned long long)count_lines(a.text[i], "{\"k\":\"call\"");
    }
    CHECK_EQ(calls, 467);                                       /* every call of the trace is in one batch's summary */
    CHECK(sent_in_full >= 5);                                   /* at least the demo's five calls of 50 ms */
    CHECK(sent_in_full < 60);                                   /* and not the hundreds of fast ones */
    batch_run_done(&a);
    batch_run_done(&b);
}

static void test_batch_tail_mode(void)           /* during a tail: one second per batch, and every call in full */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(100));
    batch_set_tail(b, 1);
    CHECK_EQ(batch_due(b, SEC(100.9)), 0);
    CHECK_EQ(batch_due(b, SEC(101)), 1);

    struct ms_call wr = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);     /* fast, and still sent */
    batch_add_call(b, &wr, n, &INFO);
    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(101), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(strstr(nth_line(t, "{\"k\":\"hello\"", 0), "\"tail\":true}") != NULL);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 1);
        CHECK_EQ(count_lines(t, "{\"k\":\"sum\""), 1);
    }
    free(t);

    batch_set_tail(b, 0);                         /* back to normal */
    CHECK_EQ(batch_due(b, SEC(102)), 0);
    batch_add_call(b, &wr, n, &INFO);
    t = batch_build(b, SEC(111), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(strstr(nth_line(t, "{\"k\":\"hello\"", 0), "\"tail\":false}") != NULL);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 0);
    }
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_switch_tail_ends_the_interval(void)   /* a batch marked "tail" holds every call of its time span */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    struct ms_call fast = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);
    size_t len = 0;

    batch_due(b, SEC(100));
    CHECK_EQ(batch_switch_tail(b, 0, SEC(101)), 0);             /* it is off already: nothing to do */
    batch_add_call(b, &fast, n, &INFO);                         /* a fast call in a normal interval: counted, not sent in full */

    CHECK_EQ(batch_switch_tail(b, 1, SEC(103)), 1);             /* the server asks for a tail: the interval that runs ends first */
    char *t = batch_build(b, SEC(103), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        const char *hello = nth_line(t, "{\"k\":\"hello\"", 0);
        CHECK(strstr(hello, "\"tail\":false}") != NULL);        /* it was a normal interval, cut short */
        CHECK(strstr(hello, "\"from_us\":100000000,\"to_us\":103000000,") != NULL);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 0);
        CHECK_EQ(count_lines(t, "{\"k\":\"sum\""), 1);
    }
    free(t);
    CHECK_EQ(batch_switch_tail(b, 1, SEC(103)), 0);             /* now it switches... */
    CHECK_EQ(batch_switch_tail(b, 1, SEC(103.5)), 0);           /* ...and stays on */

    batch_add_call(b, &fast, n, &INFO);
    CHECK_EQ(batch_due(b, SEC(103.9)), 0);
    CHECK_EQ(batch_due(b, SEC(104)), 1);                        /* one second per batch */
    t = batch_build(b, SEC(104), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(strstr(nth_line(t, "{\"k\":\"hello\"", 0), "\"tail\":true}") != NULL);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 1);         /* every call in full */
    }
    free(t);

    batch_add_call(b, &fast, n, &INFO);
    CHECK_EQ(batch_switch_tail(b, 0, SEC(104.4)), 1);           /* the tail's time is up in the middle of a second */
    t = batch_build(b, SEC(104.4), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(strstr(nth_line(t, "{\"k\":\"hello\"", 0), "\"tail\":true}") != NULL);
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 1);         /* the call of that last part is not lost */
    }
    free(t);
    CHECK_EQ(batch_switch_tail(b, 0, SEC(104.4)), 0);
    batch_add_call(b, &fast, n, &INFO);
    CHECK_EQ(batch_due(b, SEC(110)), 0);                        /* back to ten seconds, counted from the switch */
    CHECK_EQ(batch_due(b, SEC(114.4)), 1);
    t = batch_build(b, SEC(114.4), &src, &len);
    CHECK(t != NULL && strstr(t, "\"tail\":false}") != NULL && count_lines(t, "{\"k\":\"call\"") == 0);
    free(t);
    CHECK_EQ(batch_seq(b), 4);
    batch_free(b);

    b = batch_new("car-2", "r2", 10, MS(10));                   /* a tail that is on before the first event: no interval to end */
    CHECK_EQ(batch_switch_tail(b, 1, SEC(5)), 0);
    batch_due(b, SEC(5));
    CHECK_EQ(batch_due(b, SEC(6)), 1);
    batch_free(b);
    names_free(n);
}

static void test_batch_stays_under_the_server_limit(void)       /* the server refuses a batch over 1 MB */
{
    struct names *n = demo_names();
    /* Names of 150 characters make a call line of about 650 bytes: 2,000 of them, the most a
     * tail batch holds, would be 1.3 MB. So it is the size that cuts here, not the count.
     * (Review finding: with shorter names the count cut first, and the size was never tested.) */
    char client[160] = "/usr/bin/", server[160] = "/usr/bin/";
    memset(client + 9, 'c', 150);
    memset(server + 9, 's', 150);
    names_set(n, C, client);
    names_set(n, S, server);
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(100));
    batch_set_tail(b, 1);
    struct ms_call c = coded(typed(a_call(123.456, 789.012, MS_REPLIED), 0x027, 0), 0, 1234567890123LL);
    for (int i = 0; i < 3000; i++) { c.ctid = 1 + i; batch_add_call(b, &c, n, &INFO); }

    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(101), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(len <= BATCH_MAX_BYTES);
        CHECK(len > 0 && t[len - 1] == '\n');                   /* the last line is whole */
        const char *hello = nth_line(t, "{\"k\":\"hello\"", 0);
        int in_full = count_lines(t, "{\"k\":\"call\"");
        CHECK(in_full >= 1000 && in_full < NOTABLE_TAIL_MAX);   /* fewer than the count allows: the size cut them */
        CHECK(len > BATCH_MAX_BYTES - 2000);                    /* and the batch is as full as it may be */
        CHECK_EQ(num_of(hello, "calls_left_out"), 3000ULL - (unsigned long long)in_full);   /* what did not fit is counted */
        CHECK_EQ(calls_in_sum_rows(t), 3000);                   /* and still in the summary */
        CHECK(is_json(nth_line(t, "{\"k\":\"call\"", in_full - 1)));
    }
    free(t);
    batch_free(b);
    names_free(n);
}

/* ---------------------------------------------------------------- chains and deadlocks on the wire */

/* A call with its place in a chain, as the tracker hands it out. */
static struct ms_call linked(struct ms_call c, uint64_t id, uint64_t parent, uint64_t root, int depth, int root_open)
{
    c.id = id; c.parent_id = parent; c.root_id = root; c.depth = depth; c.root_open = root_open;
    return c;
}

static int ends_with(const char *text, const char *end)
{
    size_t tl = strlen(text), el = strlen(end);
    return tl >= el && strcmp(text + tl - el, end) == 0;
}

static int count_text(const char *text, const char *what)   /* how often `what` is in text */
{
    int n = 0;
    for (const char *p = text; (p = strstr(p, what)) != NULL; p += strlen(what)) n++;
    return n;
}

static void test_call_json_has_the_link(void)     /* five keys say where a call stands in its chain */
{
    struct names *n = demo_names();
    struct buf b;
    buf_init(&b);

    struct ms_call in = linked(coded(typed(a_call(0.2, 50.0, MS_REPLIED), 0x200, 0), 0, 0), 815, 812, 812, 1, 1);
    call_json(&b, &in, n, &INFO, 0);              /* the --json line */
    CHECK(ends_with(buf_text(&b), ",\"errno\":null,\"error\":null,\"id\":815,\"parent\":812,\"root\":812,\"guess\":false,\"handed\":false}"));
    CHECK(is_json(buf_text(&b)));
    buf_reset(&b);
    call_json(&b, &in, n, &INFO, 1);              /* a batch's line: the same keys, before the two words */
    CHECK(ends_with(buf_text(&b), ",\"error\":null,\"id\":815,\"parent\":812,\"root\":812,\"guess\":false,\"handed\":false,"
                                  "\"show_type\":\"0x200\",\"show_result\":\"ok\"}"));

    struct ms_call top = linked(a_call(2.0, 50.0, MS_REPLIED), 812, 0, 812, 0, 0);
    top.handed = 1;                               /* another thread answered it */
    buf_reset(&b);
    call_json(&b, &top, n, &INFO, 0);
    CHECK(ends_with(buf_text(&b), ",\"id\":812,\"parent\":null,\"root\":812,\"guess\":false,\"handed\":true}"));   /* a top call has no parent */

    in.guess = 1;
    buf_reset(&b);
    call_json(&b, &in, n, &INFO, 0);
    CHECK(ends_with(buf_text(&b), ",\"id\":815,\"parent\":812,\"root\":812,\"guess\":true,\"handed\":false}"));
    CHECK(is_json(buf_text(&b)));
    buf_free(&b);
    names_free(n);
}

/* The lines of one tree, kept as a unit: "T<i>.0", "T<i>.1", ... Its top call took top_ms. */
static void keep_tree(struct notable *n, int i, double top_ms, int lines, uint64_t cut)
{
    struct ms_call c = a_call(0.0, top_ms, MS_REPLIED);
    c.t_end = SEC(100) + MS(i);
    c.t_send = c.t_end - MS(top_ms);
    c.t_recv = c.t_send;
    char text[256];
    int  len = 0;
    for (int k = 0; k < lines; k++) len += snprintf(text + len, sizeof(text) - (size_t)len, "%sT%d.%d", k > 0 ? "\n" : "", i, k);
    notable_keep_tree(n, &c, text, (size_t)len, (size_t)lines, cut);
}

static void test_notable_tree_is_kept_whole(void)
{
    struct notable *n = notable_new(MS(10));
    const char *const *lines = NULL;
    uint64_t left = 99;
    keep_numbered(n, 1, 20.0, 0);
    keep_tree(n, 2, 60.0, 3, 0);
    keep_numbered(n, 3, 30.0, 0);
    size_t got = notable_take(n, &lines, &left);
    CHECK_EQ(got, 3);                             /* three units: a line, a tree, a line */
    CHECK_EQ(left, 0);
    if (lines != NULL && got == 3) {
        CHECK_STR(lines[0], "L1");
        CHECK_STR(lines[1], "T2.0\nT2.1\nT2.2");   /* the tree's lines stay together, the top call first */
        CHECK_STR(lines[2], "L3");
    }
    notable_free(n);
}

static void test_notable_tree_that_does_not_fit_is_counted(void)   /* the limit of 200 counts lines, and half a tree is never sent */
{
    struct notable *n = notable_new(MS(10));
    const char *const *lines = NULL;
    uint64_t left = 0;

    for (int i = 0; i < 199; i++) keep_numbered(n, i, 100.0 + i, 0);   /* 199 lines; the fastest took 100 ms */
    keep_tree(n, 300, 50.0, 3, 0);                /* 3 lines, room for 1, and faster than all: left out whole */
    keep_tree(n, 301, 900.0, 3, 0);               /* slower than all: the two fastest lines go to make room */
    keep_tree(n, 302, 950.0, 2, 236);             /* a tree of 238 calls, cut to its 2 slowest by the caller */
    size_t got = notable_take(n, &lines, &left);
    CHECK_EQ(got, 197);
    CHECK_EQ(left, 3 + 2 + 2 + 236);
    if (lines != NULL && got == 197) {
        CHECK_STR(lines[0], "L4");                /* L0 to L3 went */
        CHECK_STR(lines[195], "T301.0\nT301.1\nT301.2");
        CHECK_STR(lines[196], "T302.0\nT302.1");
    }

    for (int i = 0; i < 100; i++) keep_tree(n, i, 500.0 - i, 3, 0);    /* 300 lines in trees of 3: 66 trees fit */
    CHECK_EQ(notable_take(n, &lines, &left), 66);
    CHECK_EQ(left, 34 * 3);
    notable_free(n);
}

static void test_batch_sends_a_tree_whole(void)   /* a slow top call arrives with the fast calls inside it */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(2670));

    struct ms_call in = linked(coded(typed(a_call(0.1, 2.9, MS_REPLIED), 0x102, 0), 0, 64), 2, 1, 1, 1, 1);   /* 3 ms, inside call 1 */
    in.cpid = S; in.spid = S2; in.stid = 5;
    struct ms_call other = linked(coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64), 3, 0, 3, 0, 0);   /* a fast call of its own */
    other.spid = S2; other.stid = 5;
    struct ms_call top = linked(coded(typed(a_call(2.0, 50.0, MS_REPLIED), 0x200, 0), 0, 0), 1, 0, 1, 0, 0);    /* 52 ms */

    batch_add_call(b, &in, n, &INFO);             /* it ends first, and waits for its top call */
    batch_add_call(b, &other, n, &INFO);
    batch_add_call(b, &top, n, &INFO);

    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(2676), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(every_line_is_json(t));
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), 2);          /* the slow call and the fast one inside it; not the other */
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 0), "\"total_us\":52000,") != NULL);          /* the top call first */
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 0), ",\"id\":1,\"parent\":null,\"root\":1,") != NULL);
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 1), "\"total_us\":3000,") != NULL);
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 1), ",\"id\":2,\"parent\":1,\"root\":1,\"guess\":false,\"handed\":false,\"show_type\":\"write\"") != NULL);
        CHECK(strstr(t, "\"calls_left_out\":0,") != NULL);
        CHECK_EQ(calls_in_sum_rows(t), 3);                      /* the summary counts every call, as before */
    }
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_fast_tree_is_not_sent(void)   /* a tree is sent when one of its calls is slow or got no reply */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(2670));
    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;

    struct ms_call in = linked(a_call(0.1, 2.9, MS_REPLIED), 2, 1, 1, 1, 1);
    in.cpid = S; in.spid = S2; in.stid = 5;
    struct ms_call top = linked(a_call(1.0, 4.0, MS_REPLIED), 1, 0, 1, 0, 0);      /* 5 ms: not slow */
    batch_add_call(b, &in, n, &INFO);
    batch_add_call(b, &top, n, &INFO);
    char *t = batch_build(b, SEC(2676), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 0);
    CHECK(t != NULL && calls_in_sum_rows(t) == 2);
    free(t);

    in = linked(a_call(0, 0.5, MS_UNBLOCKED), 12, 11, 11, 1, 1);                  /* the call inside got no reply */
    in.cpid = S; in.spid = S2; in.stid = 0; in.t_recv = 0;
    top = linked(a_call(1.0, 4.0, MS_REPLIED), 11, 0, 11, 0, 0);
    batch_add_call(b, &in, n, &INFO);
    batch_add_call(b, &top, n, &INFO);
    t = batch_build(b, SEC(2677), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 2);                   /* so the whole tree goes */
    CHECK(t != NULL && strstr(nth_line(t, "{\"k\":\"call\"", 0), ",\"id\":11,\"parent\":null,") != NULL);
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_tail_keeps_each_call_at_its_end(void)   /* edge case: a chain ends during a live tail */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(2674));
    batch_set_tail(b, 1);
    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;

    struct ms_call in = linked(a_call(0.1, 2.9, MS_REPLIED), 2, 1, 1, 1, 1);
    in.cpid = S; in.spid = S2; in.stid = 5;
    batch_add_call(b, &in, n, &INFO);
    char *t = batch_build(b, SEC(2675), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 1);                   /* it scrolls by now, not when its top call ends */
    CHECK(t != NULL && strstr(t, ",\"id\":2,\"parent\":1,") != NULL);
    free(t);

    struct ms_call top = linked(a_call(2.0, 50.0, MS_REPLIED), 1, 0, 1, 0, 0);
    batch_add_call(b, &top, n, &INFO);
    t = batch_build(b, SEC(2676), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 1);                   /* the top call alone: nothing is sent twice */
    CHECK(t != NULL && strstr(t, ",\"id\":1,\"parent\":null,") != NULL);
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_big_tree_keeps_its_slowest(void)   /* edge case: a tree of 300 calls with a slow top call */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, SEC(2670));
    for (int i = 2; i <= 300; i++) {              /* 299 calls inside, 20 us to 3 ms */
        struct ms_call in = linked(a_call(0, 0.01 * i, MS_REPLIED), (uint64_t)i, 1, 1, 1, 1);
        in.cpid = S; in.spid = S2; in.stid = 5;
        batch_add_call(b, &in, n, &INFO);
    }
    struct ms_call top = linked(a_call(2.0, 98.0, MS_REPLIED), 1, 0, 1, 0, 0);
    batch_add_call(b, &top, n, &INFO);

    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, SEC(2676), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK_EQ(count_lines(t, "{\"k\":\"call\""), NOTABLE_TREE_MAX);
        CHECK(strstr(t, "\"calls_left_out\":236,") != NULL);     /* 300 less 64 */
        CHECK(strstr(nth_line(t, "{\"k\":\"call\"", 0), ",\"id\":1,\"parent\":null,") != NULL);   /* the top call is always in */
        CHECK(strstr(t, ",\"id\":300,\"parent\":1,") != NULL);   /* the slowest inside it */
        CHECK(strstr(t, ",\"id\":238,\"parent\":1,") != NULL);   /* the 63rd slowest */
        CHECK(strstr(t, ",\"id\":237,\"parent\":1,") == NULL);
        CHECK(strstr(t, ",\"id\":2,\"parent\":1,") == NULL);
        CHECK_EQ(calls_in_sum_rows(t), 300);
    }
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_end_sends_what_is_kept(void)   /* a call is never kept for good for a top call that does not end */
{
    struct names *n = demo_names();
    struct batch *b = batch_new("car-2", "r1", 1, MS(10));
    batch_due(b, SEC(2674));
    struct batch_src src = { NULL, n, &INFO, NULL, 0, NULL };
    size_t len = 0;

    struct ms_call slow = linked(a_call(1.0, 19.0, MS_REPLIED), 2, 1, 1, 1, 1);    /* 20 ms, inside a call that is still open */
    slow.cpid = S; slow.spid = S2; slow.stid = 5;
    struct ms_call fast = linked(a_call(0.1, 0.9, MS_REPLIED), 3, 1, 1, 1, 1);
    fast.cpid = S; fast.spid = S2; fast.stid = 5;
    batch_add_call(b, &slow, n, &INFO);
    batch_add_call(b, &fast, n, &INFO);
    char *t = batch_build(b, SEC(2675), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 0);                   /* kept: its top call may still end */
    free(t);

    t = batch_build(b, SEC(2680), &src, &len);    /* five seconds after it ended: it goes alone */
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 1);
    CHECK(t != NULL && strstr(t, ",\"id\":2,\"parent\":1,") != NULL);             /* the slow one; the fast one is only counted */
    free(t);

    slow.id = 5; slow.t_end += SEC(6); slow.t_send += SEC(6); slow.t_recv += SEC(6);
    batch_add_call(b, &slow, n, &INFO);
    batch_end(b);                                 /* the trace ends: nothing waits any longer */
    t = batch_build(b, SEC(2681), &src, &len);
    CHECK(t != NULL && count_lines(t, "{\"k\":\"call\"") == 1);
    CHECK(t != NULL && strstr(t, ",\"id\":5,\"parent\":1,") != NULL);
    free(t);
    batch_free(b);
    names_free(n);
}

static void test_batch_open_rows_have_the_link(void)
{
    struct names *n = demo_names();
    struct tracker *tr = tracker_new(NULL, NULL);
    feed(tr, MS_RUNNING, 0.5, 0, C, 1, 0, 0);
    feed(tr, MS_SMSG, 1.0, 0, S, 0, 1, 0);                      /* demo_client sends to demo_server */
    feed(tr, MS_BLOCKED, 1.1, 0, C, 1, 0, 0);
    feed(tr, MS_RUNNING, 1.2, 0, S, 1, 0, 0);
    feed(tr, MS_RMSG, 3.0, 0, S, 0, 1, 0);                      /* demo_server/1 has the message */
    feed(tr, MS_SMSG, 4.0, 0, S2, 0, 2, 0);                     /* and sends to pipe, which does not take it */
    feed(tr, MS_BLOCKED, 4.1, 0, S, 1, 0, 0);

    struct batch *b = batch_new("car-2", "r1", 10, MS(10));
    batch_due(b, MS(0.5));
    struct batch_src src = { tr, n, &INFO, NULL, 0, NULL };
    size_t len = 0;
    char *t = batch_build(b, MS(100), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(every_line_is_json(t));
        CHECK_EQ(count_lines(t, "{\"k\":\"open\""), 2);
        CHECK(strstr(t, "{\"k\":\"open\",\"client\":\"demo_client\",\"ctid\":1,\"server\":\"demo_server\",\"age_us\":99000,\"received\":true,"
                        "\"id\":1,\"parent\":null,\"root\":1,\"stid\":1,\"deadlock\":0}\n") != NULL);
        CHECK(strstr(t, "{\"k\":\"open\",\"client\":\"demo_server\",\"ctid\":1,\"server\":\"pipe\",\"age_us\":96000,\"received\":false,"
                        "\"id\":2,\"parent\":1,\"root\":1,\"stid\":null,\"deadlock\":0}\n") != NULL);   /* made inside call 1; no thread has it */
    }
    free(t);
    batch_free(b);
    tracker_free(tr);
    names_free(n);
}

static void look_for_deadlocks(struct deadlock *d, struct tracker *tr)
{
    struct ms_open o[128];
    size_t k = tracker_open(tr, o, 128);
    deadlock_check(d, o, k < 128 ? k : 128, tracker_now(tr));
}

static void test_batch_deadlock_rows_come_first(void)   /* the limit of 100 rows never cuts a deadlock off */
{
    enum { OTHER = 999 };                         /* a server msgscope has seen no thread of: never part of a deadlock */
    struct names *n = demo_names();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct deadlock *d = deadlock_new(NULL, NULL);

    for (int i = 1; i <= 110; i++) {              /* 110 calls blocked since the start */
        feed(tr, MS_RUNNING, 0.01 * i, 1, C2, i, 0, 0);
        feed(tr, MS_SMSG, 0.01 * i + 0.001, 1, OTHER, 0, 100 + i, 0);
        feed(tr, MS_BLOCKED, 0.01 * i + 0.002, 1, C2, i, 0, 0);
    }
    /* At 65 s: demo_client waits on demo_server, demo_server on pipe, pipe on demo_server. One thread each. */
    feed(tr, MS_RUNNING, 65000.0, 0, C, 1, 0, 0);
    feed(tr, MS_SMSG,    65000.1, 0, S, 0, 1, 0);
    feed(tr, MS_BLOCKED, 65000.2, 0, C, 1, 0, 0);
    feed(tr, MS_RUNNING, 65000.3, 0, S, 1, 0, 0);
    feed(tr, MS_RMSG,    65000.4, 0, S, 0, 1, 0);
    feed(tr, MS_SMSG,    65001.0, 0, S2, 0, 2, 0);
    feed(tr, MS_BLOCKED, 65001.1, 0, S, 1, 0, 0);
    feed(tr, MS_RUNNING, 65001.2, 0, S2, 1, 0, 0);
    feed(tr, MS_RMSG,    65001.3, 0, S2, 0, 2, 0);
    feed(tr, MS_SMSG,    65002.0, 0, S, 0, 3, 0);
    feed(tr, MS_BLOCKED, 65002.1, 0, S2, 1, 0, 0);
    look_for_deadlocks(d, tr);
    feed(tr, MS_RUNNING, 66500.0, 1, SELF, 1, 0, 0);
    look_for_deadlocks(d, tr);                    /* still there a second later: the alarm */
    CHECK_EQ(deadlock_active(d), 1);
    feed(tr, MS_RUNNING, 70000.0, 1, SELF, 1, 0, 0);

    struct batch *b = batch_new("car-2", "r1", 10, SEC(60));    /* "slow" is a minute here: the deadlock is 5 s old */
    batch_due(b, MS(1));
    struct batch_src src = { tr, n, &INFO, NULL, 0, d };
    size_t len = 0;
    char *t = batch_build(b, SEC(70), &src, &len);
    CHECK(t != NULL);
    if (t != NULL) {
        CHECK(every_line_is_json(t));
        CHECK_EQ(count_lines(t, "{\"k\":\"open\""), BATCH_MAX_OPEN);
        CHECK_EQ(count_text(t, ",\"deadlock\":1}\n"), 3);        /* its three calls, young as they are */
        for (int i = 0; i < 3; i++) CHECK(ends_with(nth_line(t, "{\"k\":\"open\"", i), ",\"deadlock\":1}"));   /* and first */
        CHECK(ends_with(nth_line(t, "{\"k\":\"open\"", 3), ",\"deadlock\":0}"));
        CHECK(strstr(t, "{\"k\":\"open\",\"client\":\"pipe\",\"ctid\":1,\"server\":\"demo_server\",\"age_us\":4998000,\"received\":false,") != NULL);
        CHECK_EQ(count_text(t, "\"client\":\"sh\""), BATCH_MAX_OPEN - 3);
    }
    free(t);

    struct batch_src plain = { tr, n, &INFO, NULL, 0, NULL };   /* nobody watches for deadlocks: no mark, and the age rule alone */
    t = batch_build(b, SEC(71), &plain, &len);
    CHECK(t != NULL && count_text(t, ",\"deadlock\":1}") == 0);
    CHECK(t != NULL && count_text(t, "\"client\":\"demo_client\"") == 0);
    free(t);
    batch_free(b);
    deadlock_free(d);
    tracker_free(tr);
    names_free(n);
}

int main(void)
{
    RUN(test_buf_grows);
    RUN(test_buf_json_string_escapes);
    RUN(test_buf_out_of_memory_is_safe);
    RUN(test_call_json_is_the_json_view_line);
    RUN(test_agg_take_resets);
    RUN(test_agg_row_cap);
    RUN(test_agg_rows_add_up);
    RUN(test_notable_slow);
    RUN(test_notable_no_reply);
    RUN(test_notable_fast_error_is_not_sent);
    RUN(test_notable_cap_keeps_the_slowest);
    RUN(test_notable_tail_keeps_all);
    RUN(test_batch_hello_line);
    RUN(test_batch_is_json_lines);
    RUN(test_batch_open_rows);
    RUN(test_batch_intervals_follow_the_trace_clock);
    RUN(test_batch_tail_mode);
    RUN(test_batch_switch_tail_ends_the_interval);
    RUN(test_batch_stays_under_the_server_limit);
    RUN(test_call_json_has_the_link);
    RUN(test_notable_tree_is_kept_whole);
    RUN(test_notable_tree_that_does_not_fit_is_counted);
    RUN(test_batch_sends_a_tree_whole);
    RUN(test_batch_fast_tree_is_not_sent);
    RUN(test_batch_tail_keeps_each_call_at_its_end);
    RUN(test_batch_big_tree_keeps_its_slowest);
    RUN(test_batch_end_sends_what_is_kept);
    RUN(test_batch_open_rows_have_the_link);
    RUN(test_batch_deadlock_rows_come_first);
    return T_DONE("test_batch");
}
