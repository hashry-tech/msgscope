/*
 * Tests for the command-line flags.
 *
 * Runs on any machine, from the top of the repo: make host-test
 */
#include "t.h"
#include "../src/args.h"

#define ARGV(...) (char *[]){ "msgscope", __VA_ARGS__, NULL }
#define ARGC(...) ((int)(sizeof((char *[]){ "msgscope", __VA_ARGS__ }) / sizeof(char *)))
#define PARSE(a, e, ...) args_parse(ARGC(__VA_ARGS__), ARGV(__VA_ARGS__), a, e, sizeof(e))

static void test_args_defaults(void)
{
    struct ms_args a;
    char err[120] = "x";
    char *argv[] = { "msgscope", NULL };
    memset(&a, 0xff, sizeof(a));
    CHECK_EQ(args_parse(1, argv, &a, err, sizeof(err)), 0);
    CHECK_EQ(a.view, VIEW_LINES);                 /* no flag: the lines view, live */
    CHECK_EQ(a.pid, 0);
    CHECK(a.name == NULL);
    CHECK_EQ(a.min_us, 0);
    CHECK(a.read_file == NULL);
    CHECK_EQ(a.help, 0);
    CHECK_EQ(a.no_types, 0);                      /* types and results are on by default */
}

static void test_args_every_flag(void)
{
    struct ms_args a;
    char err[120];
    CHECK_EQ(PARSE(&a, err, "--table", "--pid", "4102", "--name", "demo", "--min-us", "1500", "--read", "trace.kev"), 0);
    CHECK_EQ(a.view, VIEW_TABLE);
    CHECK_EQ(a.pid, 4102);
    CHECK_STR(a.name, "demo");
    CHECK_EQ(a.min_us, 1500);
    CHECK_STR(a.read_file, "trace.kev");
    CHECK_EQ(a.no_types, 0);

    CHECK_EQ(PARSE(&a, err, "--json", "--no-types"), 0);
    CHECK_EQ(a.view, VIEW_JSON);
    CHECK_EQ(a.no_types, 1);
    CHECK_EQ(PARSE(&a, err, "--json"), 0);
    CHECK_EQ(a.view, VIEW_JSON);
    CHECK_EQ(a.no_types, 0);
    CHECK_EQ(PARSE(&a, err, "--help"), 0);
    CHECK_EQ(a.help, 1);
    CHECK_EQ(PARSE(&a, err, "-h"), 0);
    CHECK_EQ(a.help, 1);
}

static void test_args_bad_flags(void)
{
    struct ms_args a;
    char err[120];

    CHECK_EQ(PARSE(&a, err, "--bogus"), -1);                  /* an unknown flag */
    CHECK(strstr(err, "--bogus") != NULL);
    CHECK_EQ(PARSE(&a, err, "extra"), -1);                    /* a word that is not a flag */
    CHECK(strstr(err, "extra") != NULL);

    CHECK_EQ(PARSE(&a, err, "--pid"), -1);                    /* a flag with no value */
    CHECK(strstr(err, "--pid") != NULL);
    CHECK_EQ(PARSE(&a, err, "--name"), -1);
    CHECK_EQ(PARSE(&a, err, "--read"), -1);
    CHECK_EQ(PARSE(&a, err, "--min-us"), -1);

    CHECK_EQ(PARSE(&a, err, "--pid", "abc"), -1);             /* not a number */
    CHECK_EQ(PARSE(&a, err, "--pid", "12x"), -1);
    CHECK_EQ(PARSE(&a, err, "--pid", "0"), -1);               /* not a process */
    CHECK_EQ(PARSE(&a, err, "--pid", "-4"), -1);
    CHECK_EQ(PARSE(&a, err, "--min-us", "-5"), -1);
    CHECK_EQ(PARSE(&a, err, "--min-us", "fast"), -1);
    CHECK_EQ(PARSE(&a, err, "--name", ""), -1);               /* an empty name matches everything: surely a mistake */

    CHECK_EQ(PARSE(&a, err, "--table", "--json"), -1);        /* one view at a time */
    CHECK(strstr(err, "--table") != NULL && strstr(err, "--json") != NULL);
}

static void test_args_table_needs_a_terminal(void)
{
    struct ms_args a;
    char err[160];
    CHECK_EQ(PARSE(&a, err, "--table"), 0);
    CHECK_EQ(args_check_output(&a, 1, err, sizeof(err)), 0);  /* on a terminal: fine */
    CHECK_EQ(args_check_output(&a, 0, err, sizeof(err)), -1); /* piped: refused, with a hint */
    CHECK(strstr(err, "terminal") != NULL);
    CHECK(strstr(err, "--json") != NULL);

    CHECK_EQ(PARSE(&a, err, "--table", "--read", "trace.kev"), 0);
    CHECK_EQ(args_check_output(&a, 0, err, sizeof(err)), 0);  /* a replay draws the table once: fine in a pipe */

    CHECK_EQ(PARSE(&a, err, "--json"), 0);
    CHECK_EQ(args_check_output(&a, 0, err, sizeof(err)), 0);
    char *none[] = { "msgscope", NULL };
    CHECK_EQ(args_parse(1, none, &a, err, sizeof(err)), 0);
    CHECK_EQ(args_check_output(&a, 0, err, sizeof(err)), 0);  /* the lines view is made for pipes */
}

/* ---------------------------------------------------------------- the chains view */

static void test_args_chains(void)
{
    struct ms_args a;
    char err[160];
    CHECK_EQ(PARSE(&a, err, "--chains"), 0);
    CHECK_EQ(a.view, VIEW_CHAINS);
    CHECK_EQ(args_check_output(&a, 0, err, sizeof(err)), 0);  /* it prints lines: fine in a pipe */

    CHECK_EQ(PARSE(&a, err, "--chains", "--name", "demo_", "--min-us", "1500", "--read", "trace.kev", "--no-types"), 0);
    CHECK_EQ(a.view, VIEW_CHAINS);                /* the filters and --no-types work with it */
    CHECK_STR(a.name, "demo_");
    CHECK_EQ(a.min_us, 1500);
    CHECK_EQ(a.no_types, 1);

    CHECK_EQ(PARSE(&a, err, "--chains", "--push", "http://fleet:8080"), 0);   /* and so does sending */
    CHECK_EQ(a.view, VIEW_CHAINS);

    char *none[] = { "msgscope", NULL };
    CHECK_EQ(args_parse(1, none, &a, err, sizeof(err)), 0);
    CHECK_EQ(a.view, VIEW_LINES);                 /* without the flag: what msgscope printed before */
}

static void test_args_chains_with_table_is_refused(void)   /* one view at a time */
{
    struct ms_args a;
    char err[160];
    CHECK_EQ(PARSE(&a, err, "--chains", "--table"), -1);
    CHECK(strstr(err, "--chains") != NULL && strstr(err, "--table") != NULL);
    CHECK_EQ(PARSE(&a, err, "--json", "--chains"), -1);
    CHECK(strstr(err, "--chains") != NULL && strstr(err, "--json") != NULL);
    CHECK_EQ(PARSE(&a, err, "--chains", "--quiet"), -1);      /* a view that prints nothing */
    CHECK(strstr(err, "--chains") != NULL && strstr(err, "--quiet") != NULL);
}

/* ---------------------------------------------------------------- the push flags */

static void test_args_push_flags(void)
{
    struct ms_args a;
    char err[200];
    char *none[] = { "msgscope", NULL };
    CHECK_EQ(args_parse(1, none, &a, err, sizeof(err)), 0);
    CHECK(a.push_url == NULL);                    /* without --push msgscope sends nothing anywhere */
    CHECK(a.device == NULL);
    CHECK_EQ(a.push_every_s, 10);
    CHECK_EQ(a.push_slow_ms, 10);
    CHECK_EQ(a.quiet, 0);

    CHECK_EQ(PARSE(&a, err, "--push", "http://192.168.122.1:8080", "--device", "car-2", "--push-every", "5", "--push-slow-ms", "25", "--quiet"), 0);
    CHECK_STR(a.push_url, "http://192.168.122.1:8080");
    CHECK_STR(a.device, "car-2");
    CHECK_EQ(a.push_every_s, 5);
    CHECK_EQ(a.push_slow_ms, 25);
    CHECK_EQ(a.quiet, 1);

    CHECK_EQ(PARSE(&a, err, "--push", "http://fleet:8080", "--read", "trace.kev"), 0);   /* a replay can push too */
    CHECK_STR(a.read_file, "trace.kev");
    CHECK_EQ(a.push_every_s, 10);

    CHECK_EQ(PARSE(&a, err, "--quiet", "--read", "trace.kev"), 0);                       /* --quiet needs no --push */
    CHECK_EQ(a.quiet, 1);
    CHECK_EQ(PARSE(&a, err, "--push", "http://fleet:8080", "--push-slow-ms", "0"), 0);   /* 0: every call is "slow" */
    CHECK_EQ(a.push_slow_ms, 0);
}

static void test_args_push_bad_values(void)
{
    struct ms_args a;
    char err[200];
    CHECK_EQ(PARSE(&a, err, "--push"), -1);                                        /* no value */
    CHECK_EQ(PARSE(&a, err, "--push", "192.168.122.1:8080"), -1);                  /* not a URL */
    CHECK(strstr(err, "http://") != NULL);
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--push-every", "0"), -1);  /* at least one second */
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--push-every", "soon"), -1);
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--push-every", "86401"), -1);
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--push-slow-ms", "-1"), -1);
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--device", ""), -1);
    CHECK_EQ(PARSE(&a, err, "--push", "http://h:8080", "--device"), -1);

    CHECK_EQ(PARSE(&a, err, "--device", "car-2"), -1);                             /* these only mean something with --push */
    CHECK(strstr(err, "--push") != NULL);
    CHECK_EQ(PARSE(&a, err, "--push-every", "5"), -1);
    CHECK(strstr(err, "--push") != NULL);
    CHECK_EQ(PARSE(&a, err, "--push-slow-ms", "5"), -1);

    CHECK_EQ(PARSE(&a, err, "--quiet", "--table"), -1);                            /* a view that prints nothing */
    CHECK_EQ(PARSE(&a, err, "--quiet", "--json"), -1);
}

static void test_args_https_is_refused(void)     /* edge case: --push https://... */
{
    struct ms_args a;
    char err[200];
    CHECK_EQ(PARSE(&a, err, "--push", "https://fleet.example:443"), -1);
    CHECK(strstr(err, "https") != NULL);
    CHECK(strstr(err, "http://") != NULL);        /* and it says what works */
}

static void test_args_usage_names_every_flag(void)
{
    const char *u = args_usage();
    static const char *const flags[] = { "--table", "--json", "--chains", "--pid", "--name", "--min-us", "--read", "--no-types", "--help",
                                         "--push", "--device", "--push-every", "--push-slow-ms", "--quiet" };
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) CHECK(strstr(u, flags[i]) != NULL);
    CHECK(strstr(u, "root") != NULL);
}

int main(void)
{
    RUN(test_args_defaults);
    RUN(test_args_every_flag);
    RUN(test_args_bad_flags);
    RUN(test_args_table_needs_a_terminal);
    RUN(test_args_chains);
    RUN(test_args_chains_with_table_is_refused);
    RUN(test_args_push_flags);
    RUN(test_args_push_bad_values);
    RUN(test_args_https_is_refused);
    RUN(test_args_usage_names_every_flag);
    return T_DONE("test_args");
}
