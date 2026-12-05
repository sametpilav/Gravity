#ifndef GRAVITY_TEST_HARNESS_H
#define GRAVITY_TEST_HARNESS_H

#include <stdio.h>
#include <stdlib.h>

static int g_gravity_tests_run = 0;
static int g_gravity_tests_failed = 0;

#define GRAVITY_TEST_CHECK(cond)                                                     \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            return 1;                                                                \
        }                                                                            \
    } while (0)

#define GRAVITY_RUN_TEST(fn)                                                         \
    do {                                                                             \
        ++g_gravity_tests_run;                                                       \
        if ((fn)() != 0) {                                                           \
            ++g_gravity_tests_failed;                                                \
            fprintf(stderr, "Test failed: %s\n", #fn);                               \
        }                                                                            \
    } while (0)

#define GRAVITY_TEST_SUMMARY()                                                       \
    do {                                                                             \
        printf("Executed %d tests (%d failed)\n", g_gravity_tests_run,               \
               g_gravity_tests_failed);                                              \
        return g_gravity_tests_failed == 0 ? 0 : 1;                                  \
    } while (0)

#endif /* GRAVITY_TEST_HARNESS_H */
