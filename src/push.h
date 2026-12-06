/*
 * push: sends batches to the fleet server.
 *
 * One HTTP POST per batch, over a plain socket. Phase 1 has no TLS.
 *
 * The rule that shapes this file: sending never slows the trace. A second
 * thread does all the network work. push_submit() only puts the text into a
 * small queue and returns. When the server is slow or gone, batches wait;
 * when the queue is full, the oldest one that waits is dropped and counted.
 * The batch that is being sent is never dropped, and a batch leaves the queue
 * by its number, not by its place.
 *
 * What the server's answer means (docs/wire-format.md):
 *   200 to 299            done: the batch leaves the queue
 *   400 to 499            the server will never take it: dropped and counted
 *   anything else, none   kept, and sent again after 1 s, 2 s, ... up to 10 s
 *
 * There is one sender per program. POSIX only: it also builds on a laptop.
 */
#ifndef MSGSCOPE_PUSH_H
#define MSGSCOPE_PUSH_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#define PUSH_QUEUE_MAX 30

struct push_url {
    char host[128];
    char port[8];
    char path[128];      /* "/ingest" when the URL names none */
};

/* Splits "http://host:port/path". Returns 0, or -1 with one line in err that
 * says what is wrong. "https://" is refused: phase 1 has no TLS. */
int push_parse_url(const char *url, struct push_url *out, char *err, size_t errmax);

/* The name this device reports: `flag` when given, else the hostname, else
 * "unknown". At most 64 characters. */
void push_device_name(const char *flag, char *out, size_t max);

/* An id for this start of msgscope, in hex: the clock, the process id, and a
 * third part from the time since boot and random bytes. A device with no
 * clock chip has the same clock and process id after every boot. */
void push_run_id(char *out, size_t max);

/* Starts the sender thread. 0, or -1 when the thread cannot be started. */
int push_start(const struct push_url *url);

/*
 * Hands a batch to the sender. `text` must come from malloc(); the sender
 * frees it. `seq` is the batch's number, as in its hello line.
 *
 * With may_wait 0 this never waits: a full queue drops its oldest waiting
 * batch. That is for a live trace. With may_wait 1 it waits for room
 * instead: that is for a replayed file, where there is no live trace to fall
 * behind. The wait ends when the flag given to push_watch() is set, and when
 * the server has taken no batch for 10 seconds. From then on a replay drops
 * as a live run does: it must not hang on a server that is gone.
 */
void push_submit(char *text, size_t len, uint64_t seq, int may_wait);

/* Gives the queue wait_ms to empty, then ends the sender whatever the server
 * does. What is still queued then counts as dropped. Safe to call twice.
 * After a replay (a batch came with may_wait) the time starts again with
 * every batch the server takes, unless the flag of push_watch() is set: the
 * queue is full of the file's last batches, and a slow server is no reason
 * to lose them. */
void push_stop(int wait_ms);

/* The flag a signal handler sets when msgscope is asked to stop (Ctrl+C).
 * A replay then stops waiting for the server. NULL: no such flag. */
void push_watch(const volatile sig_atomic_t *flag);

struct push_counts {
    uint64_t sent;       /* batches the server took */
    uint64_t dropped;    /* batches given up: the queue was full, the server refused them, or msgscope stopped */
    uint64_t tries;      /* requests made, with or without an answer */
};
void push_get_counts(struct push_counts *out);

/*
 * A live tail. Every answer of the server says how many seconds the device
 * should still tail (tail_s). The sender turns that into a deadline on this
 * machine's own clock: a later answer moves it, an answer of 0 ends it, and
 * with no answer at all it runs out by itself. Never more than
 * PUSH_TAIL_MAX_S ahead, whatever the server says.
 */
#define PUSH_TAIL_MAX_S 300
int  push_tail_on(void);         /* 1 while the device should tail */
long push_tail_left_ms(void);    /* how long still; 0 when it should not */

/* For tests: shorter waits and a smaller queue. 0 keeps a value as it is. */
void push_set_limits(int op_timeout_ms, int first_retry_ms, int max_retry_ms, int queue_max);
/* For tests: how long a replay waits for a server that takes nothing. 0: the usual 10 seconds. */
void push_set_patience(int ms);

#endif
