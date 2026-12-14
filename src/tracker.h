/*
 * tracker: turns trace events into finished calls.
 *
 * Plain C, no QNX header. It is fed ms_event values by the decoder (or by a
 * test) and hands out one ms_call per call that ended.
 */
#ifndef MSGSCOPE_TRACKER_H
#define MSGSCOPE_TRACKER_H

#include <stddef.h>
#include <stdint.h>

/*
 * One trace event, in plain form. Which fields are set depends on the type:
 *
 *   MS_RUNNING      cpu, pid, tid, prio   the thread now runs on that CPU
 *   MS_READY        pid, tid              the thread is ready to run
 *   MS_BLOCKED      pid, tid              the thread is send-blocked or reply-blocked
 *   MS_OTHER_STATE  pid, tid              any other thread state (receive, sleep, mutex, ...)
 *   MS_DEAD         pid, tid              the thread is dead (THDEAD). A reply to its last call may still come.
 *   MS_CREATED      pid, tid              a new thread with this id
 *   MS_SMSG        cpu, rcvid, pid       a send. pid is the SERVER. The sender runs on cpu.
 *   MS_RMSG         cpu, rcvid, pid       a receive. pid is the SERVER. The receiver runs on cpu.
 *   MS_REPLY        cpu, pid, tid         a reply. pid and tid are the CLIENT thread.
 *   MS_ERROR        cpu, pid, tid         a status-only reply (MsgError). Same fields.
 *   MS_KSEND        cpu, mtype, msub      a thread entered MsgSend. It runs on cpu. The message's type and subtype.
 *   MS_KEXIT        cpu, err, status      MsgSend returned in the thread running on cpu. err is the error
 *                                         number, or 0 when it worked; status is then the value returned.
 *   MS_PROC_NEW     pid, tid              a new process. tid holds the PARENT's pid.
 *   MS_PROC_NAME    pid, name             a process and the path it was started with
 *   MS_THREAD_NAME  pid, tid, name        a thread name
 *   MS_PROC_GONE    pid                   the process exited
 *   MS_GAP          dropped               the kernel lost events (0 = it did not say how many)
 *
 * MS_KSEND and MS_KEXIT are only in the stream when the kernel was asked for
 * them (see ktrace.h). Without them a call has no type and no result code.
 */
enum ms_ev { MS_RUNNING, MS_READY, MS_BLOCKED, MS_OTHER_STATE, MS_DEAD, MS_CREATED,
             MS_SMSG, MS_RMSG, MS_REPLY, MS_ERROR, MS_KSEND, MS_KEXIT,
             MS_PROC_NEW, MS_PROC_NAME, MS_THREAD_NAME, MS_PROC_GONE, MS_GAP };

struct ms_event { enum ms_ev type; uint64_t t_ns; int cpu, pid, tid, prio;
                  int64_t rcvid; uint32_t dropped; const char *name;
                  unsigned mtype, msub; int err; int64_t status; };

/*
 * How a call ended.
 *   MS_REPLIED    the server called MsgReply
 *   MS_STATUS     the server called MsgError: a status code only. Not always a failure.
 *   MS_UNBLOCKED  no reply: a timeout while send-blocked, or the server died
 */
enum ms_result { MS_REPLIED, MS_STATUS, MS_UNBLOCKED };

/*
 * One finished call. Times are in nanoseconds on the trace clock.
 * t_recv is 0 when the server never received the message. stid is 0 when
 * the server thread is not known.
 *
 * has_type  the entry of MsgSend was seen: mtype and msub are the message's
 *           type and subtype (its first two 16-bit words)
 * has_code  the exit of MsgSend was seen: err is the error number the client
 *           got, or 0 when the call worked; status is then the value returned
 * result    how the call ended as the server's side shows it. It is set with
 *           or without has_code.
 *
 * A call may be made inside another: a server thread that holds a client's
 * message (received, not answered) sends a message of its own.
 *
 * id         the call's number in this run, from 1, in the order calls began
 * parent_id  the call it was made inside; 0 when it was made inside none
 * root_id    the top call of its chain; its own id when it has no parent
 * depth      0 for a top call, 1 for a call inside it, and so on
 * guess      the parent is not sure: the server thread held more than one
 *            message, or its process is known not to work one message per thread
 * handed     another thread answered this call than the one that received it.
 *            The calls made inside it are then guesses too, whatever they say.
 * root_open  the top call was still open when this one ended. Always 0 for a
 *            top call.
 */
struct ms_call { int cpid, ctid, spid, stid; uint64_t t_send, t_recv, t_end;
                 enum ms_result result;
                 int has_type; unsigned mtype, msub;
                 int has_code, err; int64_t status;
                 uint64_t id, parent_id, root_id;
                 int depth, guess, handed, root_open; };

/* A call that is open right now, for the "blocked now" column. id, parent_id
 * and root_id are as in ms_call. knot is the number of the deadlock the call
 * is in, from 1, or 0 when it is in none. */
struct ms_open { int cpid, ctid, spid, stid; uint64_t t_send, t_recv; int received;
                 uint64_t id, parent_id, root_id; int knot; };

/*
 * calls    finished calls handed out
 * partial  calls the tracker could not follow from start to end, and so did not show
 * lost     events the kernel said it dropped
 * gaps     times the kernel dropped events
 *
 * partial is the sum of three reasons:
 *   no_start      a reply to a call whose send was never seen
 *   wrong_server  a reply logged while a thread of another process ran
 *   bad_order     a blocked client entered another state with no ready event,
 *                 or MsgSend returned "worked" for a call with no reply seen
 *
 * never_sent  times a thread entered MsgSend and left it with no message sent
 *             (a bad connection id). Not calls, and not part of partial.
 */
struct ms_counts { uint64_t calls, partial, lost, gaps;
                   uint64_t no_start, wrong_server, bad_order;
                   uint64_t never_sent; };

typedef void (*ms_event_cb)(const struct ms_event *ev, void *user);
typedef void (*ms_call_cb)(const struct ms_call *call, void *user);

struct tracker;

struct tracker *tracker_new(ms_call_cb cb, void *user);
void            tracker_free(struct tracker *tr);
void            tracker_feed(struct tracker *tr, const struct ms_event *ev);
const struct ms_counts *tracker_counts(const struct tracker *tr);

/* Is the call with this id still open? No once it was handed out, and no
 * when it was dropped without being handed out (events were missing). */
int             tracker_has(const struct tracker *tr, uint64_t id);

/* How many live threads of this process the tracker knows. A thread is known
 * from its first thread event of any kind until it is dead. With pid 0: the
 * threads of all processes. */
size_t          tracker_threads(const struct tracker *tr, int pid);

/* The time of the newest event fed so far: "now" on the trace clock. */
uint64_t        tracker_now(const struct tracker *tr);

/* The stream ended. Hands out every call whose reply was seen and whose exit
 * event never came: it is complete but for its result code. */
void            tracker_flush(struct tracker *tr);

/* Copies up to max open calls into out and returns how many there are in all.
 * Only calls that are blocked count: a call whose client woke up with no reply
 * seen is left out until its end is known, and so is a thread that has entered
 * MsgSend but not sent yet, and a call that already has its reply. */
size_t          tracker_open(const struct tracker *tr, struct ms_open *out, size_t max);

#endif
