/*
 * demo_client: calls demo_server over QNX message passing.
 *
 *   demo_client [--to server|relay] [--every-ms N] [--count N] [--timeout-ms N]
 *
 *   --to relay      call demo_relay instead, which calls demo_server before it
 *                   answers: a chain of two calls
 *   --every-ms N   wait N ms between calls (default 500)
 *   --count N       stop after N calls (default 0: run until stopped)
 *   --timeout-ms N  give up on a call after N ms, with TimerTimeout()
 *
 * A timeout while the server has not received the message yet ends the call
 * with no reply. A timeout after the server received it does not end the call
 * by itself: the server's channel asks the kernel to keep the client blocked
 * until the server answers.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "demo.h"

static void sleep_ms(long ms)
{
    if (ms <= 0) return;
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) { }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static long arg_num(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "demo_client: %s needs a number\n", argv[*i]);
        exit(2);
    }
    return strtol(argv[++*i], NULL, 10);
}

int main(int argc, char **argv)
{
    long every_ms = 500, count = 0, timeout_ms = 0;
    const char *to = DEMO_NAME, *to_program = "demo_server";
    int bad = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--every-ms") == 0)        every_ms = arg_num(argc, argv, &i);
        else if (strcmp(argv[i], "--count") == 0)      count = arg_num(argc, argv, &i);
        else if (strcmp(argv[i], "--timeout-ms") == 0) timeout_ms = arg_num(argc, argv, &i);
        else if (strcmp(argv[i], "--to") == 0 && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "server") == 0)     { to = DEMO_NAME; to_program = "demo_server"; }
            else if (strcmp(argv[i], "relay") == 0) { to = DEMO_RELAY_NAME; to_program = "demo_relay"; }
            else bad = 1;
        }
        else bad = 1;
        if (bad) {
            fprintf(stderr, "usage: demo_client [--to server|relay] [--every-ms N] [--count N] [--timeout-ms N]\n");
            return 2;
        }
    }

    int coid = name_open(to, 0);
    if (coid == -1) {
        fprintf(stderr, "demo_client: name_open (is %s running?): %s\n", to_program, strerror(errno));
        return 1;
    }

    for (uint32_t seq = 1; count == 0 || seq <= (uint32_t)count; seq++) {
        struct demo_msg   msg = { .type = DEMO_MSG_TYPE, .subtype = 0, .seq = seq };
        struct demo_reply rep = { 0 };

        if (timeout_ms > 0) {
            uint64_t ns = (uint64_t)timeout_ms * 1000000ULL;
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
        }

        double t0 = now_ms();
        long   rc = MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep));
        double dt = now_ms() - t0;

        if (rc == -1)
            printf("call %u: no reply after %.1f ms (%s)\n", seq, dt, strerror(errno));
        else
            printf("call %u: reply %u after %.1f ms\n", seq, rep.seq, dt);
        fflush(stdout);

        sleep_ms(every_ms);
    }

    name_close(coid);
    return 0;
}
