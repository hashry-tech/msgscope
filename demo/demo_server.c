/*
 * demo_server: a small QNX message-passing server to watch with msgscope.
 *
 *   demo_server [--busy-ms N] [--work-ms N] [--no-reply] [--call-back]
 *
 *   --busy-ms N   wait N ms before each MsgReceive(). The client is
 *                 send-blocked for that long: this is its wait time.
 *   --work-ms N   wait N ms between MsgReceive() and MsgReply(). The client
 *                 is reply-blocked for that long: this is the service time.
 *   --no-reply    never reply. A client stays blocked until it gives up;
 *                 then the kernel tells us and we end its call with an error.
 *   --call-back   before each reply, send a message to demo_relay and wait
 *                 for its answer. When the call came through demo_relay, its
 *                 one thread is waiting for this very reply and cannot
 *                 receive: a deadlock, on purpose. `slay demo_server` ends it.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "demo.h"

union recv_buf {
    struct _pulse   pulse;
    struct demo_msg msg;
    char            pad[256];
};

static void sleep_ms(long ms)
{
    if (ms <= 0) return;
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) { }
}

static long arg_ms(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "demo_server: %s needs a number\n", argv[*i]);
        exit(2);
    }
    return strtol(argv[++*i], NULL, 10);
}

int main(int argc, char **argv)
{
    long busy_ms = 0, work_ms = 0;
    int  no_reply = 0, call_back = 0, relay = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--busy-ms") == 0)       busy_ms = arg_ms(argc, argv, &i);
        else if (strcmp(argv[i], "--work-ms") == 0)  work_ms = arg_ms(argc, argv, &i);
        else if (strcmp(argv[i], "--no-reply") == 0) no_reply = 1;
        else if (strcmp(argv[i], "--call-back") == 0) call_back = 1;
        else {
            fprintf(stderr, "usage: demo_server [--busy-ms N] [--work-ms N] [--no-reply] [--call-back]\n");
            return 2;
        }
    }

    name_attach_t *att = name_attach(NULL, DEMO_NAME, 0);
    if (att == NULL) {
        perror("demo_server: name_attach");
        return 1;
    }
    if (call_back) {
        /* Our name is up, so demo_relay can find us while we look for it. No
         * message goes between the two here: name_open() asks the process manager. */
        printf("demo_server: waiting for demo_relay\n");
        fflush(stdout);
        while ((relay = name_open(DEMO_RELAY_NAME, 0)) == -1) sleep_ms(100);
    }
    printf("demo_server: ready as \"%s\" (busy %ld ms, work %ld ms%s%s)\n",
           DEMO_NAME, busy_ms, work_ms, no_reply ? ", no reply" : "", call_back ? ", calls demo_relay back" : "");
    fflush(stdout);

    for (;;) {
        union recv_buf buf;

        sleep_ms(busy_ms);
        rcvid_t rcvid = MsgReceive(att->chid, &buf, sizeof(buf), NULL);
        if (rcvid == -1) {
            perror("demo_server: MsgReceive");
            break;
        }

        if (rcvid == 0) {                       /* a pulse from the kernel */
            switch (buf.pulse.code) {
            case _PULSE_CODE_DISCONNECT:        /* a client went away */
                ConnectDetach(buf.pulse.scoid);
                break;
            case _PULSE_CODE_UNBLOCK:           /* a reply-blocked client gave up; */
#ifdef _PULSE_CODE_UNBLOCK_TIMER
            case _PULSE_CODE_UNBLOCK_TIMER:     /* the pulse value is its rcvid    */
#endif
                MsgError(buf.pulse.value.sival_int, ETIMEDOUT);
                break;
            default:
                break;
            }
            continue;
        }

        if (buf.msg.type == _IO_CONNECT) {      /* name_open() from a client */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (buf.msg.type != DEMO_MSG_TYPE) {    /* not ours */
            MsgError(rcvid, ENOSYS);
            continue;
        }

        if (no_reply)
            continue;                           /* answered only on an unblock pulse */

        sleep_ms(work_ms);
        if (call_back) {
            /* We hold a message and now wait on demo_relay. If it is the one
             * that sent it, this never returns by itself. */
            struct demo_msg   ask = { .type = DEMO_MSG_TYPE, .subtype = 0, .seq = buf.msg.seq };
            struct demo_reply got = { 0 };
            if (MsgSend(relay, &ask, sizeof(ask), &got, sizeof(got)) == -1) {
                MsgError(rcvid, errno);
                continue;
            }
        }
        struct demo_reply rep = { .seq = buf.msg.seq };
        MsgReply(rcvid, EOK, &rep, sizeof(rep));
    }

    name_detach(att, 0);
    return 1;
}
