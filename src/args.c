/* args: see args.h. */
#include "args.h"
#include "push.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *args_usage(void)
{
    return
        "msgscope: watch QNX message passing live\n"
        "\n"
        "usage: msgscope [--table | --json | --chains] [--pid N] [--name TEXT] [--min-us N] [--read FILE] [--no-types]\n"
        "                [--push URL [--device NAME] [--push-every S] [--push-slow-ms N]] [--quiet]\n"
        "\n"
        "  (no flag)      one line per finished call\n"
        "  --table        a live table: one row per pair of programs, redrawn every second\n"
        "  --json         one JSON object per finished call\n"
        "  --chains       one tree per top call: the calls made inside it, and where the time went\n"
        "  --pid N        only calls to or from process N\n"
        "  --name TEXT    only calls where a program's name contains TEXT\n"
        "  --min-us N     only calls that took at least N microseconds\n"
        "  --read FILE    replay a recorded .kev trace file instead of tracing live\n"
        "  --no-types     do not show what kind of message a call was, or what it returned\n"
        "  --help         this text\n"
        "\n"
        "sending to a fleet server, for many devices on one page:\n"
        "  --push URL          send a summary of all calls to this server, like http://192.168.1.10:8080\n"
        "  --device NAME       the name this device reports. Without it: the hostname\n"
        "  --push-every S      seconds per summary. Without it: 10\n"
        "  --push-slow-ms N    also send every call that took N milliseconds or more, in full. Without it: 10\n"
        "  --quiet             print no calls here\n"
        "\n"
        "A live run starts tracelogger, so it must be run as root.\n"
        "It also asks the kernel to log the entry and exit of every MsgSend: that gives the TYPE\n"
        "column and the real RESULT, for about 10% more trace data. --no-types leaves that out.\n"
        "With no filter the lines view prints every call on the system. Start with --table or --name.\n"
        "Calls that block each other for good are reported as a DEADLOCK, in every view.\n"
        "--pid, --name and --min-us only narrow what is printed here. The server gets every call's summary.\n";
}

/* A whole number of at least `least`. Returns 0, or -1 when text is not one. */
static int number(const char *text, long long least, long long *out)
{
    char *end;
    if (text[0] == '\0') return -1;
    long long v = strtoll(text, &end, 10);
    if (*end != '\0' || v < least) return -1;
    *out = v;
    return 0;
}

int args_parse(int argc, char **argv, struct ms_args *out, char *err, size_t errmax)
{
    int table = 0, json = 0, chains = 0;
    const char *needs_push = NULL;        /* a flag that only means something with --push */

    memset(out, 0, sizeof(*out));
    out->view = VIEW_LINES;
    out->push_every_s = 10;
    out->push_slow_ms = 10;
    if (errmax > 0) err[0] = '\0';

    for (int i = 1; i < argc; i++) {
        const char *flag = argv[i];
        int takes_value = strcmp(flag, "--pid") == 0 || strcmp(flag, "--name") == 0 ||
                          strcmp(flag, "--min-us") == 0 || strcmp(flag, "--read") == 0 ||
                          strcmp(flag, "--push") == 0 || strcmp(flag, "--device") == 0 ||
                          strcmp(flag, "--push-every") == 0 || strcmp(flag, "--push-slow-ms") == 0;
        const char *value = NULL;
        if (takes_value) {
            if (i + 1 >= argc) { snprintf(err, errmax, "%s needs a value", flag); return -1; }
            value = argv[++i];
        }

        if (strcmp(flag, "--table") == 0) {
            table = 1;
        } else if (strcmp(flag, "--json") == 0) {
            json = 1;
        } else if (strcmp(flag, "--chains") == 0) {
            chains = 1;
        } else if (strcmp(flag, "--help") == 0 || strcmp(flag, "-h") == 0) {
            out->help = 1;
        } else if (strcmp(flag, "--no-types") == 0) {
            out->no_types = 1;
        } else if (strcmp(flag, "--quiet") == 0) {
            out->quiet = 1;
        } else if (strcmp(flag, "--pid") == 0) {
            long long v;
            if (number(value, 1, &v) != 0 || v > 2147483647LL) {
                snprintf(err, errmax, "--pid needs a process id, not \"%s\"", value);
                return -1;
            }
            out->pid = (int)v;
        } else if (strcmp(flag, "--min-us") == 0) {
            if (number(value, 0, &out->min_us) != 0) {
                snprintf(err, errmax, "--min-us needs a number of microseconds, not \"%s\"", value);
                return -1;
            }
        } else if (strcmp(flag, "--name") == 0) {
            if (value[0] == '\0') { snprintf(err, errmax, "--name needs some text"); return -1; }
            out->name = value;
        } else if (strcmp(flag, "--read") == 0) {
            if (value[0] == '\0') { snprintf(err, errmax, "--read needs a file"); return -1; }
            out->read_file = value;
        } else if (strcmp(flag, "--push") == 0) {
            struct push_url u;
            if (push_parse_url(value, &u, err, errmax) != 0) return -1;      /* err says what is wrong with it */
            out->push_url = value;
        } else if (strcmp(flag, "--device") == 0) {
            if (value[0] == '\0') { snprintf(err, errmax, "--device needs a name"); return -1; }
            out->device = value;
            needs_push = flag;
        } else if (strcmp(flag, "--push-every") == 0) {
            if (number(value, 1, &out->push_every_s) != 0 || out->push_every_s > 86400) {
                snprintf(err, errmax, "--push-every needs a number of seconds from 1 to 86400, not \"%s\"", value);
                return -1;
            }
            needs_push = flag;
        } else if (strcmp(flag, "--push-slow-ms") == 0) {
            if (number(value, 0, &out->push_slow_ms) != 0 || out->push_slow_ms > 86400000LL) {
                snprintf(err, errmax, "--push-slow-ms needs a number of milliseconds, not \"%s\"", value);
                return -1;
            }
            needs_push = flag;
        } else {
            snprintf(err, errmax, "unknown flag: %s", flag);
            return -1;
        }
    }
    if (table + json + chains > 1) {                  /* one view at a time */
        snprintf(err, errmax, "%s and %s cannot be used together",
                 table ? "--table" : "--json", chains ? "--chains" : "--json");
        return -1;
    }
    if (out->quiet && (table || json || chains)) {
        snprintf(err, errmax, "--quiet prints no calls: it cannot be used with %s",
                 table ? "--table" : json ? "--json" : "--chains");
        return -1;
    }
    if (needs_push != NULL && out->push_url == NULL) {
        snprintf(err, errmax, "%s only means something with --push URL", needs_push);
        return -1;
    }
    if (table) out->view = VIEW_TABLE;
    if (json)  out->view = VIEW_JSON;
    if (chains) out->view = VIEW_CHAINS;
    return 0;
}

int args_check_output(const struct ms_args *a, int stdout_is_terminal, char *err, size_t errmax)
{
    if (errmax > 0) err[0] = '\0';
    if (a->view == VIEW_TABLE && a->read_file == NULL && !stdout_is_terminal) {
        snprintf(err, errmax, "--table needs a terminal: it redraws the screen. In a pipe, use the lines view or --json.");
        return -1;
    }
    return 0;
}
