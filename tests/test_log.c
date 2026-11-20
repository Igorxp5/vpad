/* test_log.c - logger level mapping and threshold behavior. */
#include "core/log.h"
#include "test.h"

#include <string.h>

static int test_level_names(void)
{
    EXPECT(strcmp(log_level_name(VPAD_LOG_ERROR), "error") == 0);
    EXPECT(strcmp(log_level_name(VPAD_LOG_WARN), "warn") == 0);
    EXPECT(strcmp(log_level_name(VPAD_LOG_INFO), "info") == 0);
    EXPECT(strcmp(log_level_name(VPAD_LOG_DEBUG), "debug") == 0);
    EXPECT(strcmp(log_level_name(VPAD_LOG_TRACE), "trace") == 0);
    return 0;
}

static int test_level_from_string(void)
{
    enum vpad_log_level level = VPAD_LOG_INFO;
    EXPECT_EQ_INT(log_level_from_string("warn", &level), 0);
    EXPECT_EQ_INT(level, VPAD_LOG_WARN);
    EXPECT_EQ_INT(log_level_from_string("trace", &level), 0);
    EXPECT_EQ_INT(level, VPAD_LOG_TRACE);
    /* Error path: unknown name and NULL inputs must be rejected. */
    EXPECT(log_level_from_string("loud", &level) != 0);
    EXPECT(log_level_from_string(NULL, &level) != 0);
    EXPECT(log_level_from_string("info", NULL) != 0);
    return 0;
}

static int test_threshold_get_set(void)
{
    enum vpad_log_level before = log_get_level();
    log_set_level(VPAD_LOG_ERROR);
    EXPECT_EQ_INT(log_get_level(), VPAD_LOG_ERROR);
    log_set_level(before);
    EXPECT_EQ_INT(log_get_level(), before);
    return 0;
}

void suite_log(void)
{
    RUN(test_level_names);
    RUN(test_level_from_string);
    RUN(test_threshold_get_set);
}
