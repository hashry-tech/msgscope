/*
 * src_try: steps 5 and 6 check on the target. Not the real msgscope yet: no
 * flag parsing, no root check, no terminal handling. It wires the real parts
 * together the way main() will.
 *
 *   src_try            the lines view
 *   src_try --table    the live table
 *   src_try --json     JSON lines
 *
 * Stops on Ctrl+C or SIGTERM.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "source.h"
#include "view.h"
#include "fmt.h"
#include "tick.h"

enum mode { LINES, TABLE, JSON };

static enum mode       mode = LINES;
static struct tracker *tr;
static struct names   *nm;
static struct stats   *st;
static struct filter   flt;

static void on_call(const struct ms_call *c, void *user)      /* called from tracker_feed: the lock is held */
{
    (void)user;
    if (!filter_pass(&flt, c, nm)) return;
    char cn[40], sn[40];
    fmt_name(cn, sizeof(cn), nm, c->cpid);
    fmt_name(sn, sizeof(sn), nm, c->spid);
    stats_add(st, cn, sn, c);
    if (mode == LINES) view_lines_call(stdout, c, nm, source_info());
    if (mode == JSON)  view_json_call(stdout, c, nm, source_info());
}

static void on_event(const struct ms_event *ev, void *user)
{
    (void)user;
    tick_lock();
    names_feed(nm, ev);
    tracker_feed(tr, ev);
    tick_unlock();
}

static void redraw(void *user)                                 /* the tick thread: the lock is held */
{
    (void)user;
    struct view_table v = { st, tr, nm, source_info(), &flt };
    view_table_draw(stdout, &v, 20, 1);
}

static void on_signal(int sig) { (void)sig; source_interrupt(); }

static void on_batch(void *user) { (void)user; if (mode != TABLE) fflush(stdout); }   /* one write per batch of events */

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--table") == 0) mode = TABLE;
    if (argc > 1 && strcmp(argv[1], "--json") == 0)  mode = JSON;

    nm = names_new();
    st = stats_new();
    tr = tracker_new(on_call, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    if (source_start(NULL) != 0) { fprintf(stderr, "src_try: %s\n", source_error()); return 1; }
    flt.self_pid = (int)getpid();
    flt.child_pid = source_child_pid();

    static char outbuf[1 << 16];
    setvbuf(stdout, outbuf, _IOFBF, sizeof(outbuf));       /* never a write per line: see source_on_batch */
    source_on_batch(on_batch, NULL);

    if (mode == LINES) view_lines_header(stdout);
    if (mode == TABLE) tick_start(redraw, NULL, 1000);

    int rc = source_run(on_event, NULL);
    tick_stop();
    if (rc != 0) fprintf(stderr, "src_try: %s\n", source_error());

    const struct ms_counts *c = tracker_counts(tr);
    fprintf(stderr, "src_try: stopped. %llu calls shown, %llu partial, %llu lost events in %llu gaps\n",
            (unsigned long long)stats_calls(st), (unsigned long long)c->partial,
            (unsigned long long)c->lost, (unsigned long long)c->gaps);
    source_stop();
    return rc == 0 ? 0 : 1;
}
