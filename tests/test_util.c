/* test_util.c - util module helpers: success and error paths. */
#include "test.h"
#include "util.h"

#include <stdint.h>
#include <string.h>

static int test_trim(void)
{
    char buf[] = "   hello world \t\n";
    char *out = util_trim(buf);
    EXPECT(strcmp(out, "hello world") == 0);
    char empty[] = "  \t ";
    EXPECT_EQ_INT(strlen(util_trim(empty)), 0u);
    EXPECT_EQ_INT(util_trim(NULL) == NULL, true);
    return 0;
}

static int test_str_ieq(void)
{
    EXPECT(util_str_ieq("First-Free", "first-free"));
    EXPECT(!util_str_ieq("first-free", "first_free"));
    EXPECT(!util_str_ieq("abc", "abcd"));
    EXPECT(util_str_ieq(NULL, NULL));
    EXPECT(!util_str_ieq(NULL, "x"));
    return 0;
}

static int test_str_lower(void)
{
    char buf[] = "ABCdef123";
    util_str_lower(buf);
    EXPECT(strcmp(buf, "abcdef123") == 0);
    return 0;
}

static int test_parse_u32_success(void)
{
    uint32_t v = 0;
    EXPECT_EQ_INT(util_parse_u32("0", &v), 0);
    EXPECT_EQ_INT(v, 0u);
    EXPECT_EQ_INT(util_parse_u32("42", &v), 0);
    EXPECT_EQ_INT(v, 42u);
    EXPECT_EQ_INT(util_parse_u32("4294967295", &v), 0);
    EXPECT_EQ_INT(v, UINT32_MAX);
    return 0;
}

static int test_parse_u32_errors(void)
{
    uint32_t v = 0;
    EXPECT(util_parse_u32("", &v) != 0);
    EXPECT(util_parse_u32("abc", &v) != 0);
    EXPECT(util_parse_u32("-5", &v) != 0);
    EXPECT(util_parse_u32(" 5", &v) != 0);
    EXPECT(util_parse_u32("5x", &v) != 0);
    EXPECT(util_parse_u32("4294967296", &v) != 0);  /* past UINT32_MAX */
    EXPECT(util_parse_u32("99999999999999999999999", &v) != 0);
    EXPECT(util_parse_u32(NULL, &v) != 0);
    return 0;
}

void suite_util(void)
{
    RUN(test_trim);
    RUN(test_str_ieq);
    RUN(test_str_lower);
    RUN(test_parse_u32_success);
    RUN(test_parse_u32_errors);
}
