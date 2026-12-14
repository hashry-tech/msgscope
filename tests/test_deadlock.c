/*
 * Tests for the deadlock alarm (src/deadlock.c).
 *
 * Runs on any machine: make host-test
 *
 * The tracker says which open calls are stuck, and in which knot
 * (tests/test_tracker.c). These tests hand such lists to deadlock_check()
 * and look at what it says, and when. A knot is in one of four states:
 * none, seen, alarmed, over.
 */
#include "t.h"
#include "../src/deadlock.h"

#define S_(x) ((uint64_t)((x) * 1000000000.0))

enum { A = 7001, B = 7002, C = 7003, X = 7004, Y = 7005 };

struct seen {
    int      alarms, overs;
    size_t   n, n_all;                 /* of the last event */
    int      first_cpid, last_cpid;    /* of the last event's calls */
    uint64_t formed, lasted;
};

static void on_dl(const struct dl_event *ev, void *user)
{
    struct seen *s = user;
    if (ev->kind == DL_ALARM) s->alarms++; else s->overs++;
    s->n = ev->n; s->n_all = ev->n_all;
    s->first_cpid = ev->n > 0 ? ev->calls[0].cpid : 0;
    s->last_cpid = ev->n > 0 ? ev->calls[ev->n - 1].cpid : 0;
    s->formed = ev->formed_ns; s->lasted = ev->lasted_ns;
}

static struct ms_open call(int cpid, int spid, double t_send_s, int knot)
{
    struct ms_open o;
    memset(&o, 0, sizeof(o));
    o.cpid = cpid; o.ctid = 1; o.spid = spid; o.t_send = S_(t_send_s); o.knot = knot;
    return o;
}

static void test_alarm_after_one_second(void)     /* the alarm: none > seen > alarmed */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[2] = { call(B, A, 10.2, 1), call(A, B, 10.0, 1) };

    deadlock_check(d, o, 2, S_(10.5));            /* seen for the first time */
    CHECK_EQ(s.alarms, 0);
    deadlock_check(d, o, 2, S_(11.0));            /* half a second later: not yet */
    CHECK_EQ(s.alarms, 0);
    CHECK_EQ(deadlock_active(d), 0);
    deadlock_check(d, o, 2, S_(11.5));            /* one second after the first look */
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(s.n, 2);
    CHECK_EQ(s.n_all, 2);
    CHECK_EQ(s.first_cpid, A);                    /* the oldest call first */
    CHECK_EQ(s.last_cpid, B);
    CHECK_EQ(s.formed, S_(10.2));                 /* since the last call was sent nothing could move */
    CHECK_EQ(deadlock_alarms(d), 1);
    CHECK_EQ(deadlock_active(d), 1);
    deadlock_free(d);
}

static void test_no_alarm_for_a_short_knot(void)  /* the alarm: seen > none; edge case: a timeout ends it after 300 ms */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };

    deadlock_check(d, o, 2, S_(10.3));
    deadlock_check(d, NULL, 0, S_(10.6));         /* gone */
    deadlock_check(d, NULL, 0, S_(12.0));
    CHECK_EQ(s.alarms, 0);
    CHECK_EQ(s.overs, 0);

    deadlock_check(d, o, 2, S_(20.0));            /* the same threads again, later: the second starts anew */
    deadlock_check(d, o, 2, S_(20.9));
    CHECK_EQ(s.alarms, 0);
    deadlock_check(d, o, 2, S_(21.0));
    CHECK_EQ(s.alarms, 1);
    deadlock_free(d);
}

static void test_alarm_once(void)                 /* the alarm: an alarmed knot stays alarmed, and says no more */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };

    for (int i = 0; i <= 60; i++) deadlock_check(d, o, 2, S_(10.5 + i * 0.5));
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(s.overs, 0);
    CHECK_EQ(deadlock_active(d), 1);
    deadlock_free(d);
}

static void test_over_line_when_a_timeout_ends_it(void)    /* the alarm: alarmed > over */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };

    deadlock_check(d, o, 2, S_(10.5));
    deadlock_check(d, o, 2, S_(11.5));
    CHECK_EQ(s.alarms, 1);
    deadlock_check(d, NULL, 0, S_(22.5));         /* a timeout, a signal or the end of a program */
    CHECK_EQ(s.overs, 1);
    CHECK_EQ(s.n, 2);                             /* the calls it last held */
    CHECK_EQ(s.lasted, S_(22.5) - S_(10.2));
    CHECK_EQ(deadlock_active(d), 0);
    deadlock_check(d, NULL, 0, S_(23.5));
    CHECK_EQ(s.overs, 1);                         /* said once */
    deadlock_free(d);
}

static void test_knot_that_grows_is_a_new_knot(void)       /* the alarm: alarmed > seen. No "over" line: it is not over. */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open two[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };
    struct ms_open three[3] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1), call(C, A, 15.0, 1) };

    deadlock_check(d, two, 2, S_(10.5));
    deadlock_check(d, two, 2, S_(11.5));
    CHECK_EQ(s.alarms, 1);
    deadlock_check(d, three, 3, S_(15.5));        /* a client walks into it */
    CHECK_EQ(s.overs, 0);
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(deadlock_active(d), 0);              /* the new group has to last its second too */
    deadlock_check(d, three, 3, S_(16.5));
    CHECK_EQ(s.alarms, 2);
    CHECK_EQ(s.n, 3);
    CHECK_EQ(s.formed, S_(10.2));                 /* the deadlock itself is as old as before */

    deadlock_check(d, NULL, 0, S_(30.0));
    CHECK_EQ(s.overs, 1);                         /* one deadlock, one "over" */
    CHECK_EQ(s.lasted, S_(30.0) - S_(10.2));
    deadlock_free(d);
}

static void test_two_knots_two_alarms(void)       /* each knot has its own second */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open ab[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };
    struct ms_open both[4] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1), call(X, Y, 10.8, 2), call(Y, X, 10.9, 2) };

    deadlock_check(d, ab, 2, S_(10.5));
    deadlock_check(d, both, 4, S_(11.0));
    deadlock_check(d, both, 4, S_(11.5));
    CHECK_EQ(s.alarms, 1);                        /* A and B */
    CHECK_EQ(s.first_cpid, A);
    deadlock_check(d, both, 4, S_(12.0));
    CHECK_EQ(s.alarms, 2);                        /* X and Y, a second after they were first seen */
    CHECK_EQ(s.first_cpid, X);
    CHECK_EQ(deadlock_active(d), 2);

    deadlock_check(d, ab, 2, S_(13.0));           /* X and Y are over. A and B are not. */
    CHECK_EQ(s.overs, 1);
    CHECK_EQ(s.first_cpid, X);
    CHECK_EQ(deadlock_active(d), 1);
    deadlock_free(d);
}

static void test_knot_number_may_change(void)     /* a knot is known by its threads, not by the number the tracker gave it */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open as1[2] = { call(A, B, 10.0, 1), call(B, A, 10.2, 1) };
    struct ms_open as2[4] = { call(X, Y, 5.0, 1), call(Y, X, 10.6, 1), call(B, A, 10.2, 2), call(A, B, 10.0, 2) };

    deadlock_check(d, as1, 2, S_(10.5));
    deadlock_check(d, as2, 4, S_(11.5));          /* an older knot took number 1; A and B are now number 2, in another order */
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(s.first_cpid, A);
    CHECK_EQ(s.n, 2);
    deadlock_free(d);
}

static void test_calls_in_no_knot_are_ignored(void)
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[3] = { call(C, X, 1.0, 0), call(A, B, 10.0, 1), call(B, A, 10.2, 1) };

    deadlock_check(d, o, 3, S_(10.5));
    deadlock_check(d, o, 3, S_(11.5));
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(s.n, 2);
    deadlock_check(d, o, 1, S_(12.5));            /* only the plain blocked call is left */
    CHECK_EQ(s.overs, 1);
    deadlock_free(d);
}

static void test_more_knots_than_are_remembered(void)      /* at most 16 knots at once; the rest are not looked at, and nothing breaks */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[40];
    for (int k = 0; k < 20; k++) {
        o[2 * k]     = call(100 + 2 * k, 101 + 2 * k, 10.0 + k * 0.001, k + 1);
        o[2 * k + 1] = call(101 + 2 * k, 100 + 2 * k, 10.0 + k * 0.001, k + 1);
    }
    deadlock_check(d, o, 40, S_(10.5));
    deadlock_check(d, o, 40, S_(11.5));
    CHECK_EQ(s.alarms, DEADLOCK_MAX_KNOTS);
    CHECK_EQ(deadlock_active(d), DEADLOCK_MAX_KNOTS);
    deadlock_check(d, NULL, 0, S_(12.5));
    CHECK_EQ(s.overs, DEADLOCK_MAX_KNOTS);
    deadlock_free(d);
}

static void test_a_big_knot_is_cut(void)          /* more calls than are handed out: n_all says how many there are */
{
    struct seen s = { 0 };
    struct deadlock *d = deadlock_new(on_dl, &s);
    struct ms_open o[50];
    for (int i = 0; i < 50; i++) o[i] = call(200 + i, 200 + (i + 1) % 50, 10.0 + (49 - i) * 0.001, 1);
    deadlock_check(d, o, 50, S_(10.5));
    deadlock_check(d, o, 50, S_(11.5));
    CHECK_EQ(s.alarms, 1);
    CHECK_EQ(s.n, DEADLOCK_MAX_CALLS);
    CHECK_EQ(s.n_all, 50);
    CHECK_EQ(s.first_cpid, 249);                  /* the oldest call */
    deadlock_free(d);
}

int main(void)
{
    RUN(test_alarm_after_one_second);
    RUN(test_no_alarm_for_a_short_knot);
    RUN(test_alarm_once);
    RUN(test_over_line_when_a_timeout_ends_it);
    RUN(test_knot_that_grows_is_a_new_knot);
    RUN(test_two_knots_two_alarms);
    RUN(test_knot_number_may_change);
    RUN(test_calls_in_no_knot_are_ignored);
    RUN(test_more_knots_than_are_remembered);
    RUN(test_a_big_knot_is_cut);
    return T_DONE("test_deadlock");
}
