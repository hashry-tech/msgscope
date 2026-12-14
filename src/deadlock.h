/*
 * deadlock: says when blocked calls can never end by themselves.
 *
 * The tracker works out which open calls are stuck and gives each group of
 * them a knot number (tracker_open). This part remembers the knots from one
 * look to the next. A knot that is still there one second later is handed
 * out once, as an alarm. An alarmed knot that is gone is handed out as
 * "over". A knot that goes within the second is forgotten without a word.
 *
 * Only a timeout, a signal or the end of a process can end a deadlock, and
 * msgscope cannot know that one is coming. So the alarm waits a second, and
 * the "over" line says how long it lasted.
 *
 * Plain C, no QNX header. Checked in docs/models/Chains.tla (AlarmIsReal).
 */
#ifndef MSGSCOPE_DEADLOCK_H
#define MSGSCOPE_DEADLOCK_H

#include "tracker.h"

#define DEADLOCK_WAIT_NS   1000000000ULL   /* a knot must last this long before the alarm */
#define DEADLOCK_MAX_KNOTS 16              /* knots remembered at once; more are not looked at */
#define DEADLOCK_MAX_CALLS 32              /* calls of one knot that are remembered and handed out */

enum dl_kind { DL_ALARM, DL_OVER };

/*
 * DL_ALARM  calls[0..n-1] are the knot's calls, the oldest first. n_all is how
 *           many there are in all, when that is more than DEADLOCK_MAX_CALLS.
 *           formed_ns is when the last of them was sent: since then nothing
 *           could move.
 * DL_OVER   the knot that was alarmed is gone. calls and n are what it last
 *           held. lasted_ns is the time from formed_ns to now.
 */
struct dl_event {
    enum dl_kind          kind;
    const struct ms_open *calls;
    size_t                n, n_all;
    uint64_t              formed_ns, now_ns, lasted_ns;
};

typedef void (*dl_cb)(const struct dl_event *ev, void *user);

struct deadlock;

struct deadlock *deadlock_new(dl_cb cb, void *user);
void             deadlock_free(struct deadlock *d);

/* One look. open[0..n-1] is what tracker_open() gave, now_ns is the trace
 * clock. Calls the callback for every alarm and every "over" this look gives. */
void             deadlock_check(struct deadlock *d, const struct ms_open *open, size_t n, uint64_t now_ns);

/* Alarms handed out so far. */
unsigned long long deadlock_alarms(const struct deadlock *d);

/* Knots that are alarmed right now. */
size_t           deadlock_active(const struct deadlock *d);

/* The knots that are alarmed right now, the oldest first, as DL_ALARM events
 * at now_ns: up to max of them go into out. Their calls stay valid until the
 * next deadlock_check(). Returns how many there are in all. */
size_t           deadlock_current(const struct deadlock *d, struct dl_event *out, size_t max, uint64_t now_ns);

#endif
