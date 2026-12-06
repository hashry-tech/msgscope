/*
 * msgscope: watch QNX message passing live.
 *
 * It starts tracelogger, reads the kernel trace through a pipe, matches every
 * MsgSend to its MsgReceive and MsgReply, and shows each call: who called
 * whom, how long it took, and who is blocked now.
 *
 *   tracelogger -> pipe -> source -> decoder -> tracker -> filter -> view
 *
 * Exit codes: 0 fine (also after Ctrl+C), 1 it could not run, 2 bad flags.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include "args.h"
#include "batch.h"
#include "fmt.h"
#include "ktrace.h"
#include "push.h"
#include "source.h"
#include "tick.h"
#include "view.h"

/* Where a run is. */
enum ms_session { SESSION_OFF, SESSION_STARTING, SESSION_RUNNING, SESSION_STOPPING, SESSION_STOPPED };

static volatile sig_atomic_t session = SESSION_OFF;
static volatile sig_atomic_t asked_to_stop;      /* Ctrl+C, SIGTERM, SIGHUP, or our reader went away */

static struct ms_args  args;
static struct tracker *tr;
static struct names   *nm;
static struct stats   *st;
static struct filter   flt;
static int             out_is_tty;

/* --push: what goes to the fleet server. NULL when msgscope sends nothing. */
static struct batch   *bt;
static struct filter   own;                      /* hides only msgscope's own calls: the server gets all the others */
static int             tail_wanted;              /* the server has asked for a live tail, and its time is not up */
static uint64_t        tail_looked_ns;           /* trace time when that was last looked at */

/* ---------------------------------------------------------------- to the fleet server */

/* The interval is over at trace time `now`: its batch goes to the sender. The lock is held. */
static void send_batch(uint64_t now)
{
    struct push_counts pc;
    push_get_counts(&pc);
    struct batch_src src = { tr, nm, source_info(), &own, pc.dropped };
    size_t len = 0;
    char  *text = batch_build(bt, now, &src, &len);
    /* A live trace must never wait for the network: a full queue drops a batch. A replayed
     * file has no trace to fall behind, so it waits for room, as long as the server takes
     * batches and nobody pressed Ctrl+C. */
    if (text != NULL) push_submit(text, len, batch_seq(bt), args.read_file != NULL);
}

/* ---------------------------------------------------------------- events in, calls out */

static void on_call(const struct ms_call *c, void *user)        /* inside tracker_feed: the lock is held */
{
    (void)user;
    /* The server gets every call but msgscope's own. --pid, --name and --min-us only narrow
     * what is printed here. */
    if (bt != NULL && filter_pass(&own, c, nm)) batch_add_call(bt, c, nm, source_info());

    if (!filter_pass(&flt, c, nm)) return;
    char cn[40], sn[40];
    fmt_name(cn, sizeof(cn), nm, c->cpid);
    fmt_name(sn, sizeof(sn), nm, c->spid);
    stats_add(st, cn, sn, c);
    if (args.quiet) return;
    if (args.view == VIEW_LINES) view_lines_call(stdout, c, nm, source_info());
    if (args.view == VIEW_JSON)  view_json_call(stdout, c, nm, source_info());
}

static void on_event(const struct ms_event *ev, void *user)
{
    (void)user;
    if (session == SESSION_STARTING) session = SESSION_RUNNING;            /* the stream's header is in: events flow */
    /* --no-types: a file may still hold the entry and exit of the send calls. Leave them out,
     * so that the output is the same as for a trace with none. */
    if (args.no_types && (ev->type == MS_KSEND || ev->type == MS_KEXIT)) return;
    tick_lock();
    names_feed(nm, ev);
    tracker_feed(tr, ev);
    /* An interval ends by the trace's clock, looked at with every event: a replayed file
     * then gives the same batches every time. */
    if (bt != NULL) {
        int due = batch_due(bt, ev->t_ns);
        /* A live tail: has the server asked for one, or is its time up? Looked at ten times
         * a second of trace time, not with every event. The interval that runs ends at the
         * switch, so that a batch is all tail or all normal. */
        if (ev->t_ns < tail_looked_ns || ev->t_ns - tail_looked_ns >= 100000000ULL) {
            tail_looked_ns = ev->t_ns;
            tail_wanted = push_tail_on();
        }
        if (batch_switch_tail(bt, tail_wanted, ev->t_ns)) {
            send_batch(ev->t_ns);
            batch_switch_tail(bt, tail_wanted, ev->t_ns);
        } else if (due) {
            send_batch(ev->t_ns);
        }
    }
    tick_unlock();
}

/* ---------------------------------------------------------------- types and results */

static int types_errno;      /* why the kernel refused the send events; 0 when it did not */
static int types_said;       /* the user has been told */

static void say_types_failed(void)
{
    if (types_errno == 0 || types_said) return;
    types_said = 1;
    fprintf(stderr, "msgscope: could not turn on the send events (%s). Types and results are not shown.\n",
            strerror(types_errno));
}

/* The stream's header is in, so tracelogger is running: ask the kernel to also log the entry
 * and the exit of every MsgSend. Without them msgscope still works; it shows no types. */
static void types_on(void)
{
    if (ktrace_send_events_on() == 0) return;
    types_errno = errno != 0 ? errno : EIO;
    if (!(args.view == VIEW_TABLE && out_is_tty)) say_types_failed();   /* not across the live table: it waits until the end */
}

/* One write per batch of events, never one per line: see source_on_batch. */
static void on_batch(void *user)
{
    (void)user;
    if (args.view == VIEW_TABLE) return;
    if (fflush(stdout) != 0 || ferror(stdout)) {                 /* our reader went away (msgscope | head) */
        asked_to_stop = 1;
        source_interrupt();
    }
}

/* ---------------------------------------------------------------- the table */

static int table_rows(void)
{
    struct winsize ws;
    int rows = 24;
    if (out_is_tty && ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) rows = ws.ws_row;
    return rows > 4 ? rows - 4 : 1;                              /* the top line, the header, "and N more", the cursor */
}

static void redraw(void *user)                                   /* the tick thread: the lock is held */
{
    (void)user;
    struct view_table v = { st, tr, nm, source_info(), &flt };
    view_table_draw(stdout, &v, table_rows(), 1);
}

/* ---------------------------------------------------------------- start and stop */

static void on_signal(int sig)
{
    (void)sig;
    asked_to_stop = 1;
    if (session == SESSION_STARTING || session == SESSION_RUNNING) session = SESSION_STOPPING;
    source_interrupt();                                          /* async-signal-safe: a flag and a kill() */
}

static void catch_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);                                /* the terminal closed */
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);                               /* a write to a closed pipe fails instead; see on_batch */
}

int main(int argc, char **argv)
{
    char err[200];

    if (args_parse(argc, argv, &args, err, sizeof(err)) != 0) {
        fprintf(stderr, "msgscope: %s\nTry: msgscope --help\n", err);
        return 2;
    }
    if (args.help) {
        fputs(args_usage(), stdout);
        return 0;
    }
    out_is_tty = isatty(STDOUT_FILENO);
    if (args_check_output(&args, out_is_tty, err, sizeof(err)) != 0) {
        fprintf(stderr, "msgscope: %s\n", err);
        return 2;
    }
    /* A live run starts tracelogger, and that needs root. Say so before anything is started. */
    if (args.read_file == NULL && geteuid() != 0) {
        fprintf(stderr, "msgscope: must run as root: a live run starts tracelogger, which needs root.\n"
                        "          To replay a recorded trace instead: msgscope --read FILE\n");
        return 1;
    }

    nm = names_new();
    st = stats_new();
    tr = tracker_new(on_call, NULL);
    if (nm == NULL || st == NULL || tr == NULL) { fprintf(stderr, "msgscope: out of memory\n"); return 1; }

    static char outbuf[1 << 16];
    setvbuf(stdout, outbuf, _IOFBF, sizeof(outbuf));
    catch_signals();

    struct source_opts opts = { args.read_file, NULL, args.no_types ? NULL : types_on };
    session = SESSION_STARTING;
    if (source_start(&opts) != 0) {
        fprintf(stderr, "msgscope: %s\n", source_error());
        return 1;
    }
    flt.self_pid = (int)getpid();
    flt.child_pid = source_child_pid();
    flt.pid = args.pid;
    flt.name = args.name;
    flt.min_ns = (uint64_t)args.min_us * 1000ULL;
    source_on_batch(on_batch, NULL);

    if (args.push_url != NULL) {
        struct push_url url;
        char device[72], run[40];
        push_parse_url(args.push_url, &url, err, sizeof(err));   /* args_parse has checked it */
        push_device_name(args.device, device, sizeof(device));
        push_run_id(run, sizeof(run));
        own.self_pid = flt.self_pid;
        own.child_pid = flt.child_pid;
        bt = batch_new(device, run, (unsigned)args.push_every_s, (uint64_t)args.push_slow_ms * 1000000ULL);
        if (bt == NULL || push_start(&url) != 0) {
            fprintf(stderr, "msgscope: cannot start the sender for --push\n");
            source_stop();
            return 1;
        }
        push_watch(&asked_to_stop);                              /* Ctrl+C: a replay stops waiting for the server */
    }

    int live_table = args.view == VIEW_TABLE && args.read_file == NULL;
    if (args.view == VIEW_LINES && !args.quiet) { view_lines_header(stdout); }
    if (live_table) {
        fputs("\x1b[?25l", stdout);                              /* hide the cursor while the table redraws */
        tick_start(redraw, NULL, 1000);
    }

    int rc = source_run(on_event, NULL);                         /* returns when the stream ends */

    session = SESSION_STOPPING;
    tick_stop();
    tracker_flush(tr);                                           /* calls that have their reply and still wait for their result */
    if (bt != NULL && source_info() != NULL) send_batch(tracker_now(tr));   /* the last interval, though it is not over */
    if (live_table) {
        tick_lock();
        redraw(NULL);                                            /* one last frame with everything in it */
        tick_unlock();
        fputs("\x1b[?25h", stdout);                              /* the cursor back */
    } else if (args.view == VIEW_TABLE) {                        /* a replay: the table once, plain */
        struct view_table v = { st, tr, nm, source_info(), &flt };
        view_table_draw(stdout, &v, 1000, 0);
    }
    fflush(stdout);

    const char *why = NULL;
    if (rc != 0) {
        why = source_error();                                    /* tracelogger could not start, a bad file, ... */
    } else if (args.read_file == NULL && !asked_to_stop) {
        why = "tracelogger stopped by itself. Was it killed?";   /* the stream ended and nobody asked for that */
        rc = -1;
    }
    source_stop();                                               /* ends tracelogger and waits for it */
    /* The sender gets 2 seconds to empty its queue, server or no server. After a replay
     * the 2 seconds start again with every batch the server takes. */
    if (bt != NULL) push_stop(2000);
    session = SESSION_STOPPED;

    const struct ms_counts *c = tracker_counts(tr);
    say_types_failed();                                          /* if the live table kept it back */
    if (why != NULL) fprintf(stderr, "msgscope: %s\n", why);
    if (source_error() == NULL || why == NULL || c->calls > 0)
        fprintf(stderr, "msgscope: %llu calls shown, %llu partial, %llu lost events in %llu gaps\n",
                (unsigned long long)stats_calls(st), (unsigned long long)c->partial,
                (unsigned long long)c->lost, (unsigned long long)c->gaps);
    if (bt != NULL) {
        struct push_counts pc;
        push_get_counts(&pc);
        fprintf(stderr, "msgscope: pushed %llu batches, %llu dropped\n",
                (unsigned long long)pc.sent, (unsigned long long)pc.dropped);
    }
    return rc == 0 ? 0 : 1;
}
