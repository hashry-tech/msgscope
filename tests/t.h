/* A very small test harness. Each tests/test_*.c is its own program. */
#ifndef MSGSCOPE_T_H
#define MSGSCOPE_T_H

#include <stdio.h>
#include <string.h>

static int t_pass, t_fail, t_cur;

#define CHECK(cond) do { \
    if (!(cond)) { printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); t_cur++; } \
} while (0)

#define CHECK_EQ(a, b) do { \
    long long t_a = (long long)(a), t_b = (long long)(b); \
    if (t_a != t_b) { printf("    FAIL %s:%d: %s is %lld, expected %lld\n", __FILE__, __LINE__, #a, t_a, t_b); t_cur++; } \
} while (0)

#define CHECK_STR(a, b) do { \
    const char *t_a = (a), *t_b = (b); \
    if (t_a == NULL || strcmp(t_a, t_b) != 0) { \
        printf("    FAIL %s:%d: %s is \"%s\", expected \"%s\"\n", __FILE__, __LINE__, #a, t_a ? t_a : "(null)", t_b); t_cur++; } \
} while (0)

#define RUN(fn) do { \
    t_cur = 0; fn(); \
    if (t_cur) { t_fail++; printf("FAIL %s\n", #fn); } else { t_pass++; printf("ok   %s\n", #fn); } \
} while (0)

#define T_DONE(suite) (printf("%s: %d pass, %d fail\n", suite, t_pass, t_fail), t_fail ? 1 : 0)

#endif
