/*
 * tp_live: day-one test helper. Feeds a trace stream (FIFO or .kev file) to
 * QNX's libtraceparser and reports, per wall-clock second, how many events
 * the callbacks got. If the numbers arrive second by second, the library
 * reads the stream live.
 *
 *   tp_live <path> <print-limit> <sort: default|on|off> [pid ...]
 *
 * print-limit  print the first N events in full (0 = none)
 * pid ...      only print thread and process events of these pids
 *              (communication and control events are always printed)
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/trace.h>
#include <sys/traceparser.h>

struct label { const char *name; int kind; };   /* kind: 0 thread/process, 1 comm, 2 control */

static double             t0;
static int                bucket;
static unsigned long long in_bucket, total;
static long               print_left;
static int                pids[16], npids;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void roll(void)
{
    int b = (int)(now_s() - t0);
    while (bucket < b) {
        printf("second %d: %llu events\n", bucket + 1, in_bucket);
        fflush(stdout);
        in_bucket = 0; bucket++;
    }
}

static int wanted(const struct label *l, const unsigned *buf, unsigned len)
{
    if (l->kind != 0 || npids == 0) return 1;
    for (int i = 0; i < npids; i++)
        if (len > 0 && (int)buf[0] == pids[i]) return 1;
    return 0;
}

static int cb(struct traceparser_state *st, void *user, unsigned header, unsigned t32,
              unsigned *buf, unsigned len)
{
    const struct label *l = user;
    roll();
    in_bucket++; total++;
    if (print_left > 0 && wanted(l, buf, len)) {
        const uint64_t *clk = traceparser_get_info(st, _TRACEPARSER_INFO_CLK, NULL);
        printf("  %-14s cpu=%u clk=%llu t32=%u len=%u |", l->name, _NTO_TRACE_GETCPU(header),
               clk ? (unsigned long long)*clk : 0ULL, t32, len);
        if (strstr(l->name, "NAME") && len >= 3) {
            printf(" %u %u \"%s\"", buf[0], buf[1], (const char *)&buf[2]);
        } else {
            for (unsigned i = 0; i < len && i < 8; i++) printf(" %u(0x%x)", buf[i], buf[i]);
        }
        printf("\n");
        print_left--;
    }
    return 0;
}

/* Read exactly n bytes, or fewer at end of stream. */
static ssize_t read_full(int fd, void *p, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (char *)p + got, n - got);
        if (r == 0) break;
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        got += (size_t)r;
    }
    return (ssize_t)got;
}

/*
 * The stream is: a text header that ends with "TRACE_HEADER_END::", then the
 * system page (its size is in TRACE_SYSPAGE_LEN::), then 16-byte events.
 * We read it ourselves and hand each event to the library.
 */
static int feed(struct traceparser_state *st, const char *path)
{
    static const char END[] = "TRACE_HEADER_END::";
    char   hdr[4096];
    size_t n = 0;
    int    fd = open(path, O_RDONLY);
    if (fd == -1) { perror("open"); return -1; }

    for (;;) {                                   /* byte by byte until the end marker */
        if (n >= sizeof(hdr) - 1) { printf("header too long\n"); return -1; }
        if (read_full(fd, hdr + n, 1) != 1) { printf("stream ended inside the header\n"); return -1; }
        n++;
        if (n >= sizeof(END) - 1 && memcmp(hdr + n - (sizeof(END) - 1), END, sizeof(END) - 1) == 0) break;
    }
    hdr[n] = '\0';
    const char *p = strstr(hdr, "TRACE_SYSPAGE_LEN::");
    long syspage = p ? atol(p + strlen("TRACE_SYSPAGE_LEN::")) : 0;
    p = strstr(hdr, "TRACE_CYCLES_PER_SEC::");
    printf("header %zu bytes, syspage %ld bytes, cycles per second %lld\n", n, syspage,
           p ? atoll(p + strlen("TRACE_CYCLES_PER_SEC::")) : 0LL);

    static char skip[65536];
    if (syspage < 0 || syspage > (long)sizeof(skip) || read_full(fd, skip, (size_t)syspage) != syspage) {
        printf("cannot skip the syspage\n"); return -1;
    }

    /*
     * traceparser_one_event() crashes on a state that never saw a header.
     * So give the library the header through a small regular file first:
     * header text + syspage, no events. Then feed the live events.
     */
    const char *prime = getenv("TP_PRIME");
    if (prime != NULL) {
        FILE *f = fopen(prime, "wb");
        if (f == NULL) { perror("prime file"); return -1; }
        fwrite(hdr, 1, n, f);
        fwrite(skip, 1, (size_t)syspage, f);
        fclose(f);
        errno = 0;
        int prc = traceparser(st, NULL, prime);
        printf("primed the library with %s: traceparser returned %d, errno %d\n", prime, prc, errno);
        fflush(stdout);
    }

    traceevent_t ev;
    unsigned long long fed = 0, failed = 0;
    for (;;) {
        ssize_t r = read_full(fd, &ev, sizeof(ev));
        if (r == 0) break;
        if (r != (ssize_t)sizeof(ev)) { printf("stream ended inside an event (%zd bytes)\n", r); break; }
        if (traceparser_one_event(st, &ev) != 0) failed++;
        fed++;
    }
    printf("fed %llu events, %llu calls returned an error\n", fed, failed);
    close(fd);
    return 0;
}

#define ON(cls, ev, kind) do { \
    static struct label l = { #ev, kind }; \
    if (traceparser_cs(st, &l, cb, cls, ev) == -1) printf("cannot attach %s\n", #ev); \
} while (0)

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: tp_live <path> <print-limit> <sort: default|on|off> [pid ...]\n");
        return 2;
    }
    print_left = atol(argv[2]);
    for (int i = 4; i < argc && npids < 16; i++) pids[npids++] = atoi(argv[i]);

    struct traceparser_state *st = traceparser_init(NULL);
    if (st == NULL) { perror("traceparser_init"); return 1; }
    traceparser_debug(st, stderr, _TRACEPARSER_DEBUG_ERRORS);
    if (strcmp(argv[3], "on") == 0)  traceparser_sort(st, _TRACEPARSER_SORT);
    if (strcmp(argv[3], "off") == 0) traceparser_sort(st, _TRACEPARSER_NOSORT);

    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THRUNNING, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THREADY, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THSEND, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THRECEIVE, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THREPLY, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THDEAD, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THCREATE, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THDESTROY, 0);
    ON(_NTO_TRACE_THREAD, _NTO_TRACE_THNANOSLEEP, 0);
    ON(_NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE, 0);
    ON(_NTO_TRACE_PROCESS, _NTO_TRACE_PROCDESTROY, 0);
    ON(_NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE_NAME, 0);
    ON(_NTO_TRACE_PROCESS, _NTO_TRACE_PROCDESTROY_NAME, 0);
    ON(_NTO_TRACE_PROCESS, _NTO_TRACE_PROCTHREAD_NAME, 0);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_SMSG, 1);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_RMSG, 1);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_REPLY, 1);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_ERROR, 1);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_UN, 1);
    ON(_NTO_TRACE_COMM, _NTO_TRACE_COMM_SPULSE_QUN, 1);
    ON(_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLTIME, 2);
    ON(_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLBUFFER, 2);
    ON(_NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLDROPPED, 2);

    t0 = now_s();
    int rc, e;
    if (strcmp(argv[3], "feed") == 0) {
        printf("reading \"%s\" ourselves, feeding traceparser_one_event()\n", argv[1]);
        fflush(stdout);
        errno = 0;
        rc = feed(st, argv[1]);
        e = errno;
        roll();
        printf("second %d: %llu events\n", bucket + 1, in_bucket);
        printf("feed returned %d after %.2f s, errno %d (%s), %llu callbacks in all\n",
               rc, now_s() - t0, e, strerror(e), total);
        traceparser_destroy(&st);
        return rc == 0 ? 0 : 1;
    }
    printf("calling traceparser(\"%s\"), sort %s\n", argv[1], argv[3]);
    fflush(stdout);
    errno = 0;
    rc = traceparser(st, NULL, argv[1]);
    e = errno;
    roll();
    printf("second %d: %llu events\n", bucket + 1, in_bucket);
    printf("traceparser returned %d after %.2f s, errno %d (%s), %llu events in all\n",
           rc, now_s() - t0, e, strerror(e), total);

    const unsigned *err = traceparser_get_info(st, _TRACEPARSER_INFO_ERROR, NULL);
    const char     *es  = traceparser_get_info(st, _TRACEPARSER_INFO_ERROR_STR, NULL);
    if (rc != 0) printf("library error %u: %s\n", err ? *err : 0, es ? es : "(none)");

    const char *cps = traceparser_get_info(st, _TRACEPARSER_INFO_CYCLES_PER_SEC, NULL);
    const char *cpu = traceparser_get_info(st, _TRACEPARSER_INFO_CPU_NUM, NULL);
    const char *rel = traceparser_get_info(st, _TRACEPARSER_INFO_SYS_RELEASE, NULL);
    printf("header: cycles per second %s, cpus %s, release %s\n",
           cps ? cps : "?", cpu ? cpu : "?", rel ? rel : "?");
    traceparser_destroy(&st);
    return rc == 0 ? 0 : 1;
}
