/*
 * step1_stream: step 1 of docs/tutorial-live-trace.md.
 *
 * Starts tracelogger with its output on a pipe, reads the text header of the
 * stream, and counts the 16-byte records that arrive in each burst.
 *
 *   step1_stream [BURSTS]
 *
 * BURSTS   stop after this many bursts. Without it: 5.
 *
 * Run it as root on a QNX 8.0 target. Build:
 *   qcc -Vgcc_ntox86_64 -Wall -o step1_stream step1_stream.c
 */
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/trace.h>
#include <sys/wait.h>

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

static char header[4096];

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

    printf("header: %zu bytes of text\n", n);
    printf("  TRACE_CPU_NUM         %llu\n", (unsigned long long)header_number("CPU_NUM"));
    printf("  TRACE_CYCLES_PER_SEC  %llu\n", (unsigned long long)header_number("CYCLES_PER_SEC"));
    printf("  TRACE_SYSPAGE_LEN     %llu\n", (unsigned long long)header_number("SYSPAGE_LEN"));
    for (uint64_t skip = header_number("SYSPAGE_LEN"); skip > 0; skip--)    /* the system page: binary, not needed */
        if (take(1) == NULL) die("the stream ended in the system page");
}

/* ---------------------------------------------- 3. count the records */

int main(int argc, char **argv)
{
    int  bursts = argc > 1 ? atoi(argv[1]) : 5;
    long records = 0, control = 0, threads = 0, messages = 0, other = 0;

    start_tracelogger();
    read_header();

    for (int burst = 1; burst <= bursts; ) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (have - pos < 16 && poll(&p, 1, 200) == 0) {          /* quiet for 200 ms: the burst is over */
            if (records == 0) continue;
            printf("burst %d: %5ld records (%ld bytes): control %ld, threads %ld, messages %ld, other %ld\n",
                   burst++, records, records * 16, control, threads, messages, other);
            records = control = threads = messages = other = 0;
            continue;
        }
        const unsigned char *r = take(16);
        if (r == NULL) break;

        /* The first of the record's four words is its header. Bits 10 to 14 are the class. */
        uint32_t h = (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
        switch (_NTO_TRACE_GETEVENT_C(h)) {
        case _TRACE_CONTROL_C: control++; break;
        case _TRACE_PR_TH_C:   threads++; break;
        case _TRACE_COMM_C:    messages++; break;
        default:               other++; break;
        }
        records++;
    }
    stop_tracelogger();
    return 0;
}
