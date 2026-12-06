/* tick: see tick.h. */
#include "tick.h"

#include <errno.h>
#include <pthread.h>
#include <time.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;      /* guards the tracker, the names and the stats */
static pthread_mutex_t ctl = PTHREAD_MUTEX_INITIALIZER;       /* guards `running`, and lets the thread be woken */
static pthread_cond_t  wake = PTHREAD_COND_INITIALIZER;
static pthread_t       thread;
static int             started, running, period;
static void          (*tick_fn)(void *);
static void           *tick_user;

static void *loop(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&ctl);
    while (running) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += period / 1000;
        until.tv_nsec += (long)(period % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }

        int rc = 0;
        while (running && rc != ETIMEDOUT)                    /* sleeps one period, or until tick_stop wakes it */
            rc = pthread_cond_timedwait(&wake, &ctl, &until);
        if (!running) break;

        pthread_mutex_unlock(&ctl);
        pthread_mutex_lock(&lock);
        tick_fn(tick_user);
        pthread_mutex_unlock(&lock);
        pthread_mutex_lock(&ctl);
    }
    pthread_mutex_unlock(&ctl);
    return NULL;
}

int tick_start(void (*fn)(void *user), void *user, int period_ms)
{
    if (started) return -1;
    tick_fn = fn;
    tick_user = user;
    period = period_ms > 0 ? period_ms : 1000;
    running = 1;
    if (pthread_create(&thread, NULL, loop, NULL) != 0) { running = 0; return -1; }
    started = 1;
    return 0;
}

void tick_stop(void)
{
    if (!started) return;
    pthread_mutex_lock(&ctl);
    running = 0;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&ctl);
    pthread_join(thread, NULL);
    started = 0;
}

void tick_lock(void)   { pthread_mutex_lock(&lock); }
void tick_unlock(void) { pthread_mutex_unlock(&lock); }
