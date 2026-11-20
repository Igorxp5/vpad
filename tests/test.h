/* test.h - minimal deterministic unit test framework for v-pad.
 *
 * Each test case is a `static int fn(void)` returning:
 *   0   pass
 *   1   fail (EXPECT macros return 1 automatically)
 *   77  skip (environment unavailable)
 * Suites are plain functions calling RUN(fn); test_main runs all suites
 * and prints one machine-readable SUMMARY line. */
#ifndef VPAD_TEST_H
#define VPAD_TEST_H

#include <stdio.h>

extern unsigned t_ran;
extern unsigned t_passed;
extern unsigned t_failed;
extern unsigned t_skipped;

typedef int (*test_fn)(void);

static inline void t_run_case(const char *name, test_fn fn)
{
    t_ran++;
    int rc = fn();
    if (rc == 77) {
        t_skipped++;
        printf("SKIP %s\n", name);
    } else if (rc != 0) {
        t_failed++;
        printf("FAIL %s\n", name);
    } else {
        t_passed++;
        printf("ok   %s\n", name);
    }
}

#define RUN(fn) t_run_case(#fn, fn)

#define EXPECT(cond)                                                       \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "    check failed %s:%d: %s\n", __FILE__,      \
                    __LINE__, #cond);                                      \
            return 1;                                                      \
        }                                                                  \
    } while (0)

#define EXPECT_EQ_INT(actual, expected)                                    \
    do {                                                                   \
        long long t_a_ = (long long)(actual);                              \
        long long t_b_ = (long long)(expected);                            \
        if (t_a_ != t_b_) {                                                \
            fprintf(stderr, "    check failed %s:%d: %s == %s (%lld vs %lld)\n", \
                    __FILE__, __LINE__, #actual, #expected, t_a_, t_b_);   \
            return 1;                                                      \
        }                                                                  \
    } while (0)

#define SKIP(reason)                                                       \
    do {                                                                   \
        fprintf(stderr, "    skipped %s:%d: %s\n", __FILE__, __LINE__,     \
                (reason));                                                 \
        return 77;                                                         \
    } while (0)

#endif /* VPAD_TEST_H */
