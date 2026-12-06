/*
 * ktrace: what msgscope asks of the kernel's tracing itself.
 *
 * tracelogger can only switch the whole kernel-call class on or off, and with
 * it on the trace is more than twice as big. msgscope needs four events of
 * that class: the entry and the exit of MsgSendv and of MsgSendvnc. The entry
 * holds the first bytes of the message, which is its type. The exit holds
 * what the call returned. So tracelogger is started with the class off, and
 * these four events are added here, with TraceEvent().
 *
 * It only works while a tracelogger is running, and it needs root, as
 * tracelogger does. The next tracelogger that starts sets the kernel's
 * filters again, so nothing is left behind.
 *
 * This is the only file of msgscope with QNX-only code. On another system
 * the function does nothing and fails with ENOSYS.
 */
#ifndef MSGSCOPE_KTRACE_H
#define MSGSCOPE_KTRACE_H

/* 0, or -1 with errno set. */
int ktrace_send_events_on(void);

#endif
