/*
 * demo_relay: a server in the middle, to watch a chain of calls with msgscope.
 *
 *   demo_relay [--work-ms N]
 *
 *   --work-ms N   wait N ms after each MsgReceive(), before it calls demo_server
 *
 * For each message from a client it sends the same message on to demo_server,
 * waits for the reply, and then answers its own client:
 *
 *   demo_client --to relay  >  demo_relay  >  demo_server
 *
 * `msgscope --chains` shows the two calls as one tree, and how the time
 * splits between the two servers.
 *
 * It has one thread. While it waits for demo_server it cannot receive. With
 * `demo_server --call-back` that is a deadlock: the server sends to this
 * relay before it answers, and nobody here can take the message.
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

int main(int argc, char **argv)
{
    long work_ms = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--work-ms") == 0 && i + 1 < argc) work_ms = strtol(argv[++i], NULL, 10);
        else {
            fprintf(stderr, "usage: demo_relay [--work-ms N]\n");
            return 2;
        }
    }

    name_attach_t *att = name_attach(NULL, DEMO_RELAY_NAME, 0);
    if (att == NULL) {
        perror("demo_relay: name_attach");
        return 1;
    }

    /* Our name is up before we look for demo_server, so the two can be started
     * in any order. No message goes between them here: name_open() asks the
     * process manager. */
    int server = name_open(DEMO_NAME, 0);
    if (server == -1) {
        printf("demo_relay: waiting for demo_server\n");
        fflush(stdout);
        while ((server = name_open(DEMO_NAME, 0)) == -1) sleep_ms(100);
    }
    printf("demo_relay: ready as \"%s\", calls \"%s\" (work %ld ms)\n", DEMO_RELAY_NAME, DEMO_NAME, work_ms);
    fflush(stdout);

    for (;;) {
        union recv_buf buf;

        rcvid_t rcvid = MsgReceive(att->chid, &buf, sizeof(buf), NULL);
        if (rcvid == -1) {
            perror("demo_relay: MsgReceive");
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

        sleep_ms(work_ms);

        /* We hold the client's message and call demo_server: this is the call
         * made inside the client's call. */
        struct demo_reply rep = { 0 };
        if (MsgSend(server, &buf.msg, sizeof(buf.msg), &rep, sizeof(rep)) == -1) {
            int why = errno;                    /* demo_server is gone, or it gave up on us */
            MsgError(rcvid, why);
            name_close(server);                 /* it may have been started again */
            server = name_open(DEMO_NAME, 0);
            if (server == -1) {
                fprintf(stderr, "demo_relay: demo_server is gone (%s)\n", strerror(why));
                break;
            }
            continue;
        }
        MsgReply(rcvid, EOK, &rep, sizeof(rep));
    }

    name_detach(att, 0);
    return 1;
}
