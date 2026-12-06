/*
 * tick: a second thread that calls a function at a steady pace, for the
 * table's redraw, and the one lock that it shares with the main thread.
 *
 * The main thread blocks while it reads the trace pipe, so it cannot redraw
 * by itself. It holds the lock while it feeds events to the tracker; the
 * tick thread holds it while it draws. POSIX threads only.
 */
#ifndef MSGSCOPE_TICK_H
#define MSGSCOPE_TICK_H

/* Starts the thread. fn(user) is called every period_ms, with the lock held. 0, or -1. */
int  tick_start(void (*fn)(void *user), void *user, int period_ms);

/* Stops the thread and waits for it. Safe to call when it was never started. */
void tick_stop(void);

void tick_lock(void);
void tick_unlock(void);

#endif
