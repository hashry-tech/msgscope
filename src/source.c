/* source: see source.h. */
#include "source.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

extern char **environ;

/*
 * -c       run until stopped
 * -w       wide events: thread events carry the priority
 * -D 1     flush every second, so the stream is live
 * -F1 -F2 -F7   no kernel-call, interrupt or system events: a third of the volume
 * -f -     write the stream to standard output, which is our pipe
 */
static const char *const TRACELOGGER[] = { "tracelogger", "-c", "-w", "-D", "1", "-F1", "-F2", "-F7", "-f", "-", NULL };

static int                   fd = -1;
static pid_t                 child;                 /* 0 when there is none */
static int                   live;
static int                   child_status, child_reaped;
static struct decoder       *dec;
static char                  err[240];
static volatile sig_atomic_t interrupted;
static void                (*batch_fn)(void *);
static void                 *batch_user;
static void                (*header_fn)(void);     /* called once when a live stream's header is in */
static int                   header_told;

void source_on_batch(void (*fn)(void *user), void *user)
{
    batch_fn = fn;
    batch_user = user;
}

static int fail(const char *what, int e)
{
    if (e != 0) snprintf(err, sizeof(err), "%s: %s", what, strerror(e));
    else        snprintf(err, sizeof(err), "%s", what);
    return -1;
}

int source_start(const struct source_opts *opts)
{
    err[0] = '\0';
    interrupted = 0;
    child = 0; child_reaped = 0; child_status = 0;
    header_fn = opts != NULL ? opts->on_header : NULL;
    header_told = 0;

    if (opts != NULL && opts->read_file != NULL) {
        live = 0;
        fd = open(opts->read_file, O_RDONLY);
        if (fd == -1) {
            snprintf(err, sizeof(err), "cannot open %s: %s", opts->read_file, strerror(errno));
            return -1;
        }
        return 0;
    }

    live = 1;
    const char *const *argv = opts != NULL && opts->tracelogger_argv != NULL ? opts->tracelogger_argv : TRACELOGGER;

    int p[2];
    if (pipe(p) == -1) return fail("cannot make a pipe", errno);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], STDOUT_FILENO);    /* the child's output is the pipe */
    posix_spawn_file_actions_addclose(&fa, p[0]);
    posix_spawn_file_actions_addclose(&fa, p[1]);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);                           /* only the child writes: when it is gone, our read ends */
    if (rc != 0) {
        close(p[0]);
        snprintf(err, sizeof(err), "cannot start %s: %s", argv[0], strerror(rc));
        return -1;
    }
    child = pid;
    fd = p[0];
    return 0;
}

/* Has the child exited? Collects its status if so. */
static int reap(int block)
{
    if (child == 0 || child_reaped) return 1;
    int   st;
    pid_t r;
    do { r = waitpid(child, &st, block ? 0 : WNOHANG); } while (r == -1 && errno == EINTR);
    if (r == child) { child_status = st; child_reaped = 1; return 1; }
    if (r == -1) { child_reaped = 1; return 1; }       /* not ours to wait for any more */
    return 0;
}

int source_run(ms_event_cb cb, void *user)
{
    static unsigned char buf[65536];
    int rc = 0;

    if (fd == -1) return fail("the source is not started", 0);
    dec = decoder_new(cb, user);
    if (dec == NULL) return fail("out of memory", 0);

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            if (decoder_feed(dec, buf, (size_t)n) != 0) {
                snprintf(err, sizeof(err), "%s", decoder_error(dec));
                rc = -1;
                break;
            }
            if (live && !header_told && header_fn != NULL && decoder_info(dec) != NULL) {
                /* tracelogger is up and writing: the first moment the kernel can be
                 * asked for more events than tracelogger's own flags give. */
                header_told = 1;
                header_fn();
            }
            if (batch_fn != NULL) batch_fn(batch_user);
            if (interrupted && !live) break;           /* a file never ends by itself being interrupted */
            continue;
        }
        if (n == 0) break;                             /* the stream ended */
        if (errno == EINTR) continue;                  /* a signal; the child, if told to stop, will end the stream */
        rc = fail("cannot read the trace stream", errno);
        break;
    }
    if (rc == 0) {
        decoder_finish(dec);
        if (batch_fn != NULL) batch_fn(batch_user);
    }

    if (rc == 0 && decoder_info(dec) == NULL && !interrupted) {
        /* The stream ended before its header. */
        if (live) {
            reap(1);
            if (child_reaped && WIFEXITED(child_status) && WEXITSTATUS(child_status) != 0)
                snprintf(err, sizeof(err), "tracelogger could not start (exit code %d). Is another tracelogger running?",
                         WEXITSTATUS(child_status));
            else
                snprintf(err, sizeof(err), "tracelogger wrote nothing and stopped. Is another tracelogger running?");
        } else {
            snprintf(err, sizeof(err), "the file is empty or is not a kernel trace");
        }
        rc = -1;
    }
    return rc;
}

void source_interrupt(void)
{
    interrupted = 1;
    if (child > 0 && !child_reaped) kill(child, SIGTERM);   /* its exit ends the stream, and with it source_run */
}

void source_stop(void)
{
    if (child > 0 && !child_reaped) {
        kill(child, SIGTERM);
        for (int i = 0; i < 200 && !reap(0); i++) {         /* give it 2 seconds */
            struct timespec ts = { 0, 10 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
        if (!child_reaped) { kill(child, SIGKILL); reap(1); }
    }
    child = 0;
    if (fd != -1) { close(fd); fd = -1; }
    if (dec != NULL) { decoder_free(dec); dec = NULL; }
}

const char *source_error(void)
{
    return err[0] != '\0' ? err : NULL;
}

const struct ms_trace_info *source_info(void)
{
    return dec != NULL ? decoder_info(dec) : NULL;
}

int source_child_pid(void)
{
    return child_reaped ? 0 : (int)child;
}
