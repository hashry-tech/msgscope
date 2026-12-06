/*
 * Tests for the views, the stats, the filter and
 * the tick thread.
 *
 * Runs on any machine, from the top of the repo: make host-test
 */
#include "t.h"
#include "t_json.h"
#include "../src/view.h"
#include "../src/fmt.h"
#include "../src/tick.h"

#include <stdlib.h>
#include <time.h>

#define MS(x) ((uint64_t)((x) * 1000000.0))
#define SEC(x) ((uint64_t)((x) * 1000000000.0))

enum { C = 2502680, S = 2441238, C2 = 2805784, S2 = 143370, SELF = 7001, LOGGER = 7002 };

/* The header of the recorded traces: booted at 23:55:09. */
static const struct ms_trace_info INFO = { 2, 1, 3553914434ULL, 2, 23 * 3600 + 55 * 60 + 9, "8.0.0", "x86pc" };

static struct names *demo_names(void)
{
    struct names *n = names_new();
    names_set(n, C, "./demo_client");
    names_set(n, S, "./demo_server");
    names_set(n, S2, "/system/bin/pipe");
    names_set(n, SELF, "/tmp/msgscope");
    names_set(n, LOGGER, "/system/bin/tracelogger");
    return n;
}

/* A call that ended at 2674.812 s after boot, which is 00:39:43.812. */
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

/* Runs a view into a string. */
static char   *cap_buf;
static size_t  cap_len;
static FILE   *cap_open(void)  { cap_buf = NULL; cap_len = 0; return open_memstream(&cap_buf, &cap_len); }
static char   *cap_close(FILE *f) { fclose(f); return cap_buf; }

/* ---------------------------------------------------------------- formatting */

static void test_fmt_durations(void)
{
    char b[16];
    fmt_dur(b, sizeof(b), 0);            CHECK_STR(b, "0us");
    fmt_dur(b, sizeof(b), 15400);        CHECK_STR(b, "15us");
    fmt_dur(b, sizeof(b), 999400);       CHECK_STR(b, "999us");
    fmt_dur(b, sizeof(b), MS(1));        CHECK_STR(b, "1.0ms");
    fmt_dur(b, sizeof(b), MS(51.3));     CHECK_STR(b, "51.3ms");
    fmt_dur(b, sizeof(b), MS(51.26));    CHECK_STR(b, "51.3ms");
    fmt_dur(b, sizeof(b), MS(3001.2));   CHECK_STR(b, "3001.2ms");
    fmt_dur(b, sizeof(b), SEC(12.34));   CHECK_STR(b, "12.3s");
    fmt_dur(b, sizeof(b), SEC(86400));   CHECK_STR(b, "86400.0s");
}

static void test_fmt_time_of_day(void)   /* trace times count from boot; the header says when that was */
{
    char b[24];
    fmt_tod(b, sizeof(b), &INFO, SEC(2674.812), 1);  CHECK_STR(b, "00:39:43.812");   /* past midnight */
    fmt_tod(b, sizeof(b), &INFO, SEC(2674.812), 0);  CHECK_STR(b, "00:39:43");
    fmt_tod(b, sizeof(b), &INFO, 0, 1);              CHECK_STR(b, "23:55:09.000");
    fmt_tod(b, sizeof(b), NULL, SEC(2674.812), 1);   CHECK_STR(b, "2674.812");       /* no header: seconds since boot */
}

static void test_fmt_names_and_counts(void)
{
    struct names *n = demo_names();
    char b[40];
    fmt_name(b, sizeof(b), n, C);        CHECK_STR(b, "demo_client");
    fmt_name(b, sizeof(b), n, 4242);     CHECK_STR(b, "pid 4242");
    fmt_who(b, sizeof(b), n, C, 3);      CHECK_STR(b, "demo_client/3");
    fmt_who(b, sizeof(b), n, S, 0);      CHECK_STR(b, "demo_server");
    fmt_who(b, sizeof(b), n, 4242, 1);   CHECK_STR(b, "pid 4242/1");
    fmt_count(b, sizeof(b), 0);          CHECK_STR(b, "0");
    fmt_count(b, sizeof(b), 999);        CHECK_STR(b, "999");
    fmt_count(b, sizeof(b), 1204);       CHECK_STR(b, "1,204");
    fmt_count(b, sizeof(b), 1234567);    CHECK_STR(b, "1,234,567");
    CHECK_STR(fmt_result(MS_REPLIED), "reply");
    CHECK_STR(fmt_result(MS_STATUS), "status");
    CHECK_STR(fmt_result(MS_UNBLOCKED), "unblocked");
    names_free(n);
}

/* A call with its type (the entry of MsgSend was seen). */
static struct ms_call typed(struct ms_call c, unsigned mtype, unsigned msub)
{
    c.has_type = 1; c.mtype = mtype; c.msub = msub;
    return c;
}

/* A call with its result code (the exit of MsgSend was seen). err 0: it worked and returned status. */
static struct ms_call coded(struct ms_call c, int err, int64_t status)
{
    c.has_code = 1; c.err = err; c.status = status;
    return c;
}

static void test_fmt_type(void)          /* the TYPE column */
{
    char b[32];
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    fmt_type(b, sizeof(b), &c);                        CHECK_STR(b, "-");        /* no entry event: not known */
    c = typed(c, 0x102, 0);  fmt_type(b, sizeof(b), &c);  CHECK_STR(b, "write");
    c = typed(c, 0x100, 2);  fmt_type(b, sizeof(b), &c);  CHECK_STR(b, "open");     /* a connect is named by its subtype */
    c = typed(c, 0x040, 0);  fmt_type(b, sizeof(b), &c);  CHECK_STR(b, "mem_map");
    c = typed(c, 0x200, 0);  fmt_type(b, sizeof(b), &c);  CHECK_STR(b, "0x200");    /* edge case: a program's own type */
    c = typed(c, 0x000, 0);  fmt_type(b, sizeof(b), &c);  CHECK_STR(b, "sys_conf"); /* type 0 is a real type, not "unknown" */
}

static void test_fmt_outcome(void)       /* the RESULT column */
{
    char b[32];
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);

    /* no exit event: today's words */
    fmt_outcome(b, sizeof(b), &c);                     CHECK_STR(b, "reply");
    c.result = MS_STATUS;     fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "status");
    c.result = MS_UNBLOCKED;  fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "unblocked");

    /* with an exit event: ok, or the error by name */
    c = coded(a_call(2.0, 50.0, MS_REPLIED), 0, 64);     fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "ok");
    c = coded(a_call(2.0, 50.0, MS_STATUS), 0, 0);       fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "ok");        /* MsgError(EOK) */
    c = coded(a_call(2.0, 50.0, MS_STATUS), 2, 0);       fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "ENOENT");
    c = coded(a_call(0, 101.8, MS_UNBLOCKED), 260, 0);   fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "ETIMEDOUT");
    c = coded(a_call(2.0, 50.0, MS_STATUS), 999, 0);     fmt_outcome(b, sizeof(b), &c);  CHECK_STR(b, "errno 999"); /* edge case: no name */
}

/* ---------------------------------------------------------------- the lines view */

static void test_lines_view(void)
{
    struct names *n = demo_names();
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    FILE *f = cap_open();
    view_lines_header(f);
    view_lines_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK_STR(s,
        "TIME        " "  " "CLIENT             " "  " "SERVER             " "  " "TYPE         " "  " "    WAIT" "  " " SERVICE" "  " "   TOTAL" "  " "RESULT\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "demo_server/1      " "  " "-            " "  " "   2.0ms" "  " "  50.0ms" "  " "  52.0ms" "  " "reply\n");
    free(s);
    names_free(n);
}

static void test_lines_view_other_results(void)
{
    struct names *n = demo_names();
    FILE *f = cap_open();

    struct ms_call st = a_call(0.012, 0.085, MS_STATUS);          /* a fast status reply from a resource manager */
    st.spid = S2; st.stid = 5;
    view_lines_call(f, &st, n, &INFO);

    struct ms_call un = a_call(0, 101.8, MS_UNBLOCKED);           /* timed out before the server received it */
    un.t_recv = 0; un.stid = 0;
    view_lines_call(f, &un, n, &INFO);

    struct ms_call gone = a_call(0.5, 1001.3, MS_UNBLOCKED);      /* the server died after it received */
    gone.cpid = 4242; gone.ctid = 7;                              /* and a client we have no name for */
    view_lines_call(f, &gone, n, &INFO);

    char *s = cap_close(f);
    CHECK_STR(s,
        "00:39:43.812" "  " "demo_client/1      " "  " "pipe/5             " "  " "-            " "  " "    12us" "  " "    85us" "  " "    97us" "  " "status\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "demo_server        " "  " "-            " "  " "       -" "  " "       -" "  " " 101.8ms" "  " "unblocked\n"
        "00:39:43.812" "  " "pid 4242/7         " "  " "demo_server/1      " "  " "-            " "  " "   500us" "  " "       -" "  " "1001.8ms" "  " "unblocked\n");
    free(s);
    names_free(n);
}

static void test_lines_view_type_and_code(void)  /* the TYPE column, and RESULT from the exit event */
{
    struct names *n = demo_names();
    FILE *f = cap_open();

    struct ms_call wr = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);   /* a write of 64 bytes */
    wr.spid = S2; wr.stid = 5;
    view_lines_call(f, &wr, n, &INFO);

    struct ms_call op = coded(typed(a_call(0.010, 0.041, MS_STATUS), 0x100, 2), 2, 0);     /* open() of a path that is not there */
    op.spid = S2; op.stid = 5;
    view_lines_call(f, &op, n, &INFO);

    struct ms_call to = coded(typed(a_call(0, 101.8, MS_UNBLOCKED), 0x200, 0), 260, 0);    /* the demo's call, timed out */
    to.t_recv = 0; to.stid = 0;
    view_lines_call(f, &to, n, &INFO);

    struct ms_call nc = typed(a_call(2.0, 50.0, MS_REPLIED), 0x200, 0);                    /* a type, but the exit event never came */
    view_lines_call(f, &nc, n, &INFO);

    struct ms_call lg = coded(typed(a_call(0.001, 0.002, MS_REPLIED), 0x027, 0), 0, 0);    /* a long type name keeps the columns */
    lg.spid = S2; lg.stid = 5;
    view_lines_call(f, &lg, n, &INFO);

    char *s = cap_close(f);
    CHECK_STR(s,
        "00:39:43.812" "  " "demo_client/1      " "  " "pipe/5             " "  " "write        " "  " "    12us" "  " "    85us" "  " "    97us" "  " "ok\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "pipe/5             " "  " "open         " "  " "    10us" "  " "    41us" "  " "    51us" "  " "ENOENT\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "demo_server        " "  " "0x200        " "  " "       -" "  " "       -" "  " " 101.8ms" "  " "ETIMEDOUT\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "demo_server/1      " "  " "0x200        " "  " "   2.0ms" "  " "  50.0ms" "  " "  52.0ms" "  " "reply\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "pipe/5             " "  " "proc_get_all_" "  " "     1us" "  " "     2us" "  " "     3us" "  " "ok\n");
    free(s);
    names_free(n);
}

static void test_lines_view_long_names_keep_the_columns(void)
{
    struct names *n = demo_names();
    names_set(n, C, "/usr/bin/a_program_with_a_very_long_name_indeed");
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    FILE *f = cap_open();
    view_lines_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK_STR(s,
        "00:39:43.812" "  " "a_program_with_a_/1" "  " "demo_server/1      " "  " "-            " "  " "   2.0ms" "  " "  50.0ms" "  " "  52.0ms" "  " "reply\n");
    free(s);
    names_free(n);
}

/* The name is cut, never the thread id: "procnto-smp-instr/16" must not show as thread 1. */
static void test_fmt_who_fit(void)
{
    struct names *n = demo_names();
    names_set(n, 1, "/proc/boot/procnto-smp-instr");
    char b[64];
    fmt_who_fit(b, sizeof(b), n, 1, 9, 19);       CHECK_STR(b, "procnto-smp-instr/9");    /* 19 characters: it fits */
    fmt_who_fit(b, sizeof(b), n, 1, 16, 19);      CHECK_STR(b, "procnto-smp-inst/16");    /* 20: one letter of the name goes */
    fmt_who_fit(b, sizeof(b), n, 1, 123, 19);     CHECK_STR(b, "procnto-smp-ins/123");
    fmt_who_fit(b, sizeof(b), n, 1, 0, 19);       CHECK_STR(b, "procnto-smp-instr");      /* no thread: the name alone */
    fmt_who_fit(b, sizeof(b), n, C, 1, 19);       CHECK_STR(b, "demo_client/1");          /* a short name is not touched */
    fmt_who_fit(b, sizeof(b), n, 4242, 7, 19);    CHECK_STR(b, "pid 4242/7");
    names_set(n, C, "/usr/bin/a_program_with_a_very_long_name_indeed");
    fmt_who_fit(b, sizeof(b), n, C, 0, 19);       CHECK_STR(b, "a_program_with_a_ve");    /* no thread id to keep */
    fmt_who_fit(b, sizeof(b), n, C, 12, 19);      CHECK_STR(b, "a_program_with_a/12");
    fmt_who_fit(b, sizeof(b), n, C, 2147483647, 6);  CHECK_STR(b, "/21474");              /* a width too small for the id: cut, no overflow */
    char tiny[8];
    fmt_who_fit(tiny, sizeof(tiny), n, 1, 16, 19);   CHECK_STR(tiny, "proc/16");          /* a small buffer: still the id, still ended */
    names_free(n);
}

static void test_lines_view_long_name_keeps_the_thread_id(void)
{
    struct names *n = demo_names();
    names_set(n, 1, "/proc/boot/procnto-smp-instr");
    struct ms_call c = coded(typed(a_call(0.001, 0.002, MS_REPLIED), 0x040, 0), 0, 0);
    c.spid = 1; c.stid = 16;
    FILE *f = cap_open();
    view_lines_call(f, &c, n, &INFO);
    c.stid = 9;
    view_lines_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK_STR(s,
        "00:39:43.812" "  " "demo_client/1      " "  " "procnto-smp-inst/16" "  " "mem_map      " "  " "     1us" "  " "     2us" "  " "     3us" "  " "ok\n"
        "00:39:43.812" "  " "demo_client/1      " "  " "procnto-smp-instr/9" "  " "mem_map      " "  " "     1us" "  " "     2us" "  " "     3us" "  " "ok\n");
    free(s);
    names_free(n);
}

/* ---------------------------------------------------------------- the JSON view */

/* The JSON checker is in t_json.h. */

static void test_json_view(void)
{
    struct names *n = demo_names();
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    FILE *f = cap_open();
    view_json_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK_STR(s,
        "{\"t\":\"00:39:43.812\",\"end_us\":2674812000,"
        "\"client\":{\"pid\":2502680,\"tid\":1,\"name\":\"demo_client\"},"
        "\"server\":{\"pid\":2441238,\"tid\":1,\"name\":\"demo_server\"},"
        "\"wait_us\":2000,\"service_us\":50000,\"total_us\":52000,\"result\":\"reply\","
        "\"type\":null,\"type_id\":null,\"ok\":null,\"status\":null,\"errno\":null,\"error\":null}\n");
    free(s);
    names_free(n);
}

/* One call through the JSON view; returns the text from "result" on. The caller frees *whole. */
static const char *json_tail(const struct ms_call *c, const struct names *n, char **whole)
{
    FILE *f = cap_open();
    view_json_call(f, c, n, &INFO);
    *whole = cap_close(f);
    char *nl = strchr(*whole, '\n');
    if (nl != NULL) *nl = '\0';
    CHECK(is_json(*whole));
    const char *tail = strstr(*whole, "\"result\"");
    return tail != NULL ? tail : "";
}

static void test_json_view_type_and_code(void)   /* six new keys; the old ones stay */
{
    struct names *n = demo_names();
    char *w;

    struct ms_call wr = coded(typed(a_call(0.012, 0.085, MS_REPLIED), 0x102, 0), 0, 64);
    CHECK_STR(json_tail(&wr, n, &w),
        "\"result\":\"reply\",\"type\":\"_IO_WRITE\",\"type_id\":258,\"ok\":true,\"status\":64,\"errno\":null,\"error\":null}");
    free(w);

    struct ms_call op = coded(typed(a_call(0.010, 0.041, MS_STATUS), 0x100, 2), 2, 0);
    CHECK_STR(json_tail(&op, n, &w),
        "\"result\":\"status\",\"type\":\"_IO_CONNECT_OPEN\",\"type_id\":256,\"ok\":false,\"status\":null,\"errno\":2,\"error\":\"ENOENT\"}");
    free(w);

    struct ms_call to = coded(typed(a_call(0, 101.8, MS_UNBLOCKED), 0x200, 0), 260, 0);    /* a type with no name: the number alone */
    CHECK_STR(json_tail(&to, n, &w),
        "\"result\":\"unblocked\",\"type\":null,\"type_id\":512,\"ok\":false,\"status\":null,\"errno\":260,\"error\":\"ETIMEDOUT\"}");
    free(w);

    struct ms_call un = coded(typed(a_call(2.0, 50.0, MS_STATUS), 0x106, 0), 999, 0);      /* an error number with no name */
    CHECK_STR(json_tail(&un, n, &w),
        "\"result\":\"status\",\"type\":\"_IO_DEVCTL\",\"type_id\":262,\"ok\":false,\"status\":null,\"errno\":999,\"error\":null}");
    free(w);

    struct ms_call nc = typed(a_call(2.0, 50.0, MS_REPLIED), 0x101, 0);                    /* a type, but no exit event */
    CHECK_STR(json_tail(&nc, n, &w),
        "\"result\":\"reply\",\"type\":\"_IO_READ\",\"type_id\":257,\"ok\":null,\"status\":null,\"errno\":null,\"error\":null}");
    free(w);

    struct ms_call ng = coded(a_call(2.0, 50.0, MS_REPLIED), 0, -5);                       /* a negative status is still a number */
    CHECK_STR(json_tail(&ng, n, &w),
        "\"result\":\"reply\",\"type\":null,\"type_id\":null,\"ok\":true,\"status\":-5,\"errno\":null,\"error\":null}");
    free(w);
    names_free(n);
}

static void test_json_view_missing_parts(void)   /* no name, no receive, no server thread: null, not a guess */
{
    struct names *n = demo_names();
    struct ms_call c = a_call(0, 101.8, MS_UNBLOCKED);
    c.t_recv = 0; c.stid = 0; c.cpid = 4242;
    FILE *f = cap_open();
    view_json_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK_STR(s,
        "{\"t\":\"00:39:43.812\",\"end_us\":2674812000,"
        "\"client\":{\"pid\":4242,\"tid\":1,\"name\":null},"
        "\"server\":{\"pid\":2441238,\"tid\":null,\"name\":\"demo_server\"},"
        "\"wait_us\":null,\"service_us\":null,\"total_us\":101800,\"result\":\"unblocked\","
        "\"type\":null,\"type_id\":null,\"ok\":null,\"status\":null,\"errno\":null,\"error\":null}\n");
    free(s);
    names_free(n);
}

static void test_json_view_escapes_names(void)
{
    struct names *n = demo_names();
    names_set(n, C, "we\"ird\\na\tme\x01");
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    FILE *f = cap_open();
    view_json_call(f, &c, n, &INFO);
    char *s = cap_close(f);
    CHECK(strstr(s, "\"name\":\"we\\\"ird\\\\na\\tme\\u0001\"") != NULL);
    char *nl = strchr(s, '\n');
    if (nl) *nl = '\0';
    CHECK(is_json(s));
    free(s);
    names_free(n);
}

/* Every line of a whole recorded trace, through the decoder, the tracker and the JSON view. */
struct replay { struct tracker *tr; struct names *nm; const struct decoder *dec; struct decoder *d; FILE *out; unsigned long long calls; };
static void replay_call(const struct ms_call *c, void *user)
{
    struct replay *r = user;
    r->calls++;
    view_json_call(r->out, c, r->nm, decoder_info(r->d));
}
static void replay_event(const struct ms_event *ev, void *user)
{
    struct replay *r = user;
    names_feed(r->nm, ev);
    tracker_feed(r->tr, ev);
}

/* Replays a trace into JSON lines. Checks that every line parses, and counts the lines, the
 * demo client's calls to the demo server, and of those the ones that say "ok":true. */
static void json_lines_of(const char *path, unsigned long long want_calls, unsigned long long want_demo, unsigned long long want_demo_ok)
{
    struct replay r;
    memset(&r, 0, sizeof(r));
    r.nm = names_new();
    r.tr = tracker_new(replay_call, &r);
    r.d = decoder_new(replay_event, &r);
    r.out = cap_open();

    FILE *in = fopen(path, "rb");
    CHECK(in != NULL);
    if (in != NULL) {
        static unsigned char buf[65536];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), in)) > 0) decoder_feed(r.d, buf, got);
        decoder_finish(r.d);
        tracker_flush(r.tr);
        fclose(in);
    }
    char *s = cap_close(r.out);
    unsigned long long lines = 0, bad = 0, demo = 0, demo_ok = 0;
    for (char *line = s; line != NULL && *line != '\0'; ) {
        char *nl = strchr(line, '\n');
        if (nl != NULL) *nl = '\0';
        lines++;
        if (!is_json(line)) { if (bad++ < 3) printf("    not JSON: %.120s\n", line); }
        if (strstr(line, "\"name\":\"demo_client\"") && strstr(line, "\"name\":\"demo_server\"")) {
            demo++;
            if (strstr(line, "\"type_id\":512,\"ok\":true,\"status\":0,")) demo_ok++;
        }
        line = nl != NULL ? nl + 1 : NULL;
    }
    CHECK_EQ(r.calls, want_calls);                /* every call in the trace */
    CHECK_EQ(lines, want_calls);
    CHECK_EQ(bad, 0);
    CHECK_EQ(demo, want_demo);
    CHECK_EQ(demo_ok, want_demo_ok);
    free(s);
    decoder_free(r.d);
    tracker_free(r.tr);
    names_free(r.nm);
}

static void test_json_lines(void)
{
    json_lines_of("tests/fixtures/t3a.kev", 599, 2, 0);   /* the two calls the demo client made; no send events in this trace */
    json_lines_of("tests/fixtures/t9a.kev", 467, 5, 5);   /* five calls, each with the demo's type and "ok" */
}

/* ---------------------------------------------------------------- the filter */

static void test_self_is_hidden(void)
{
    struct names *n = demo_names();
    struct filter f = { SELF, LOGGER, 0, NULL, 0 };
    struct ms_call c = a_call(2.0, 50.0, MS_REPLIED);
    CHECK_EQ(filter_pass(&f, &c, n), 1);          /* the demo: shown */
    c.cpid = SELF;   CHECK_EQ(filter_pass(&f, &c, n), 0);   /* msgscope writing to the terminal */
    c.cpid = LOGGER; CHECK_EQ(filter_pass(&f, &c, n), 0);   /* its tracelogger */
    c.cpid = C; c.spid = SELF;   CHECK_EQ(filter_pass(&f, &c, n), 0);
    c.spid = LOGGER;             CHECK_EQ(filter_pass(&f, &c, n), 0);
    CHECK_EQ(filter_pass_open(&f, SELF, S2, n), 0);
    CHECK_EQ(filter_pass_open(&f, C, S, n), 1);
    c = a_call(2.0, 50.0, MS_REPLIED);
    CHECK_EQ(filter_pass(NULL, &c, n), 1);        /* no filter: everything */
    names_free(n);
}

static void test_filter_pid_name_min(void)
{
    struct names *n = demo_names();
    struct ms_call demo = a_call(2.0, 50.0, MS_REPLIED);          /* demo_client -> demo_server, 52 ms */
    struct ms_call pipe = a_call(0.01, 0.05, MS_STATUS);          /* demo_client -> pipe, 60 us */
    pipe.spid = S2;
    struct ms_call other = a_call(1.0, 1.0, MS_REPLIED);          /* two processes we have no names for */
    other.cpid = 4242; other.spid = 4243;

    struct filter by_pid = { 0, 0, S, NULL, 0 };
    CHECK_EQ(filter_pass(&by_pid, &demo, n), 1);
    CHECK_EQ(filter_pass(&by_pid, &pipe, n), 0);
    by_pid.pid = C;                                               /* the pid may be either side */
    CHECK_EQ(filter_pass(&by_pid, &pipe, n), 1);
    CHECK_EQ(filter_pass(&by_pid, &other, n), 0);

    struct filter by_name = { 0, 0, 0, "server", 0 };             /* part of a name is enough */
    CHECK_EQ(filter_pass(&by_name, &demo, n), 1);
    CHECK_EQ(filter_pass(&by_name, &pipe, n), 0);
    CHECK_EQ(filter_pass(&by_name, &other, n), 0);                /* no name: no match */
    CHECK_EQ(filter_pass_open(&by_name, C, S, n), 1);
    CHECK_EQ(filter_pass_open(&by_name, C, S2, n), 0);

    struct filter slow = { 0, 0, 0, NULL, MS(1) };                /* --min-us 1000 */
    CHECK_EQ(filter_pass(&slow, &demo, n), 1);
    CHECK_EQ(filter_pass(&slow, &pipe, n), 0);
    CHECK_EQ(filter_pass_open(&slow, C, S2, n), 1);               /* an open call has no duration yet */

    struct filter both = { 0, 0, C, "pipe", MS(1) };              /* every rule must agree */
    CHECK_EQ(filter_pass(&both, &demo, n), 0);
    CHECK_EQ(filter_pass(&both, &pipe, n), 0);
    names_free(n);
}

/* ---------------------------------------------------------------- the stats */

static void feed(struct tracker *tr, enum ms_ev type, double t_ms, int cpu, int pid, int tid, int64_t rcvid)
{
    struct ms_event e;
    memset(&e, 0, sizeof(e));
    e.type = type; e.t_ns = MS(t_ms); e.cpu = cpu; e.pid = pid; e.tid = tid; e.rcvid = rcvid;
    tracker_feed(tr, &e);
}

static void test_stats_avg_max(void)
{
    struct names *n = demo_names();
    struct stats *st = stats_new();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct stats_row row[8];
    struct ms_call a = a_call(2, 48, MS_REPLIED), b = a_call(2, 50, MS_REPLIED), c = a_call(0, 101, MS_UNBLOCKED);
    stats_add(st, "demo_client", "demo_server", &a);              /* 50 ms */
    stats_add(st, "demo_client", "demo_server", &b);              /* 52 ms */
    stats_add(st, "demo_client", "demo_server", &c);              /* 101 ms, no reply */
    struct ms_call p = a_call(0.01, 0.05, MS_STATUS);
    stats_add(st, "demo_client", "pipe", &p);                     /* 60 us */

    CHECK_EQ(stats_calls(st), 4);
    CHECK_EQ(stats_rows(st, tr, n, NULL, row, 8), 2);
    CHECK_STR(row[0].client, "demo_client");                      /* the worst first */
    CHECK_STR(row[0].server, "demo_server");
    CHECK_EQ(row[0].calls, 3);
    CHECK_EQ(row[0].unblocked, 1);
    CHECK_EQ(row[0].total_ns, MS(203));
    CHECK_EQ(row[0].max_ns, MS(101));
    CHECK_EQ(row[0].blocked, 0);
    CHECK_STR(row[1].server, "pipe");
    CHECK_EQ(row[1].calls, 1);
    CHECK_EQ(row[1].max_ns, 60000);

    CHECK_EQ(stats_rows(st, tr, n, NULL, row, 1), 2);             /* fewer rows asked for: still says how many there are */
    CHECK_STR(row[0].server, "demo_server");
    tracker_free(tr); stats_free(st); names_free(n);
}

static void test_stats_blocked_now(void)
{
    struct names *n = demo_names();
    struct stats *st = stats_new();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct stats_row row[8];
    struct filter f = { SELF, LOGGER, 0, NULL, 0 };

    feed(tr, MS_RUNNING, 0, 0, C, 1, 0);
    feed(tr, MS_SMSG, 1, 0, S, 0, 1);                             /* demo_client/1 -> demo_server, open since 1 ms */
    feed(tr, MS_RUNNING, 2, 0, C, 2, 0);
    feed(tr, MS_SMSG, 11, 0, S, 0, 2);                            /* demo_client/2 -> demo_server, open since 11 ms */
    feed(tr, MS_RUNNING, 12, 1, SELF, 1, 0);
    feed(tr, MS_SMSG, 13, 1, S2, 0, 7);                           /* msgscope itself, writing to the terminal */
    feed(tr, MS_RUNNING, 39, 1, S, 1, 0);                         /* "now" is 39 ms */

    CHECK_EQ(stats_rows(st, tr, n, &f, row, 8), 1);               /* a pair with no finished call still gets a row */
    CHECK_STR(row[0].client, "demo_client");
    CHECK_STR(row[0].server, "demo_server");
    CHECK_EQ(row[0].calls, 0);
    CHECK_EQ(row[0].blocked, 2);
    CHECK_EQ(row[0].oldest_ns, MS(38));                           /* the older of the two: 39 - 1 */

    feed(tr, MS_REPLY, 40, 1, C, 1, 0);                           /* both end */
    feed(tr, MS_REPLY, 41, 1, C, 2, 0);
    CHECK_EQ(stats_rows(st, tr, n, &f, row, 8), 0);               /* nothing finished was added, nothing is open: no row */
    tracker_free(tr); stats_free(st); names_free(n);
}

static void test_stats_open_call_ranks_by_its_age(void)   /* a call stuck for 3 s goes above a pair whose worst was 50 ms */
{
    struct names *n = demo_names();
    struct stats *st = stats_new();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct stats_row row[8];
    struct ms_call a = a_call(2, 48, MS_REPLIED);
    stats_add(st, "demo_client", "demo_server", &a);
    feed(tr, MS_RUNNING, 0, 0, C2, 1, 0);
    feed(tr, MS_SMSG, 1, 0, S2, 0, 7);
    feed(tr, MS_RUNNING, 3001, 0, S, 1, 0);

    CHECK_EQ(stats_rows(st, tr, n, NULL, row, 8), 2);
    CHECK_STR(row[0].client, "pid 2805784");                      /* no name known for C2 */
    CHECK_STR(row[0].server, "pipe");
    CHECK_EQ(row[0].blocked, 1);
    CHECK_STR(row[1].server, "demo_server");
    tracker_free(tr); stats_free(st); names_free(n);
}

/* ---------------------------------------------------------------- the table view */

static void test_table_view(void)
{
    struct names *n = demo_names();
    struct stats *st = stats_new();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct filter f = { SELF, LOGGER, 0, NULL, 0 };
    struct view_table v = { st, tr, n, &INFO, &f };

    struct ms_call a = a_call(2, 48, MS_REPLIED), b = a_call(2, 50, MS_REPLIED), c = a_call(0, 101, MS_UNBLOCKED);
    stats_add(st, "demo_client", "demo_server", &a);
    stats_add(st, "demo_client", "demo_server", &b);
    stats_add(st, "demo_client", "demo_server", &c);
    struct ms_call p = a_call(0.01, 0.05, MS_STATUS);
    for (int i = 0; i < 1204; i++) stats_add(st, "ksh", "pipe", &p);

    feed(tr, MS_RUNNING, 2674774, 0, C, 1, 0);
    feed(tr, MS_SMSG, 2674774, 0, S, 0, 1);                       /* one call open for 38 ms */
    feed(tr, MS_RUNNING, 2674812, 0, S, 1, 0);                    /* "now": 00:39:43 */

    FILE *o = cap_open();
    view_table_draw(o, &v, 20, 0);
    char *s = cap_close(o);
    CHECK_STR(s,
        "msgscope  QNX 8.0.0 x86pc  pairs 2  calls 1,207  lost 0  partial 0  00:39:43\n"
        "CLIENT             " "  " "SERVER             " "  " "   CALLS" "  " "     AVG" "  " "     MAX" "  " "UNBLOCKED" "  " "BLOCKED NOW\n"
        "demo_client        " "  " "demo_server        " "  " "       3" "  " "  67.7ms" "  " " 101.0ms" "  " "        1" "  " "1 (38.0ms)\n"
        "ksh                " "  " "pipe               " "  " "   1,204" "  " "    60us" "  " "    60us" "  " "        0" "  " "-\n");
    free(s);

    o = cap_open();                                               /* room for one row only */
    view_table_draw(o, &v, 1, 0);
    s = cap_close(o);
    CHECK(strstr(s, "demo_server") != NULL);
    CHECK(strstr(s, "ksh") == NULL);
    CHECK(strstr(s, "... and 1 more\n") != NULL);
    free(s);

    o = cap_open();                                               /* on a terminal: home, clear, then the same */
    view_table_draw(o, &v, 20, 1);
    s = cap_close(o);
    CHECK(strncmp(s, "\x1b[H\x1b[J" "msgscope  QNX", 6 + 13) == 0);
    free(s);
    tracker_free(tr); stats_free(st); names_free(n);
}

static void test_table_view_before_the_header(void)   /* nothing read yet: it still draws */
{
    struct names *n = names_new();
    struct stats *st = stats_new();
    struct tracker *tr = tracker_new(NULL, NULL);
    struct view_table v = { st, tr, n, NULL, NULL };
    FILE *o = cap_open();
    view_table_draw(o, &v, 20, 0);
    char *s = cap_close(o);
    CHECK(strncmp(s, "msgscope  ", 10) == 0);
    CHECK(strstr(s, "pairs 0  calls 0  lost 0  partial 0") != NULL);
    CHECK(strstr(s, "CLIENT") != NULL);
    free(s);
    tracker_free(tr); stats_free(st); names_free(n);
}

/* ---------------------------------------------------------------- the tick thread */

static volatile int ticks;
static void on_tick(void *user) { (void)user; ticks++; }
static void nap_ms(int ms) { struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }

static void test_tick_runs_and_respects_the_lock(void)
{
    ticks = 0;
    CHECK_EQ(tick_start(on_tick, NULL, 10), 0);
    nap_ms(150);
    int running = ticks;
    CHECK(running >= 5);                          /* it runs by itself while the main thread does something else */

    tick_lock();                                  /* the main thread feeds the tracker: no redraw in between */
    nap_ms(20);                                   /* let a tick that was already in progress finish */
    int held = ticks;
    nap_ms(120);
    CHECK_EQ(ticks, held);
    tick_unlock();

    nap_ms(100);
    CHECK(ticks > held);                          /* and it goes on afterwards */

    tick_stop();
    int stopped = ticks;
    nap_ms(60);
    CHECK_EQ(ticks, stopped);                     /* stopped means stopped */
    tick_stop();                                  /* twice is fine */
}

int main(void)
{
    RUN(test_fmt_durations);
    RUN(test_fmt_time_of_day);
    RUN(test_fmt_names_and_counts);
    RUN(test_fmt_type);
    RUN(test_fmt_outcome);
    RUN(test_lines_view);
    RUN(test_lines_view_other_results);
    RUN(test_lines_view_type_and_code);
    RUN(test_lines_view_long_names_keep_the_columns);
    RUN(test_fmt_who_fit);
    RUN(test_lines_view_long_name_keeps_the_thread_id);
    RUN(test_json_view);
    RUN(test_json_view_type_and_code);
    RUN(test_json_view_missing_parts);
    RUN(test_json_view_escapes_names);
    RUN(test_json_lines);
    RUN(test_self_is_hidden);
    RUN(test_filter_pid_name_min);
    RUN(test_stats_avg_max);
    RUN(test_stats_blocked_now);
    RUN(test_stats_open_call_ranks_by_its_age);
    RUN(test_table_view);
    RUN(test_table_view_before_the_header);
    RUN(test_tick_runs_and_respects_the_lock);
    return T_DONE("test_views");
}
