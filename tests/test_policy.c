/* test_policy.c - policy module contract: skeleton returns -ENOSYS.
 * Real policy tests arrive with M2/M5. */
#include "policy.h"
#include "test.h"

#include <errno.h>

static int test_policy_stub(void)
{
    const struct policy_ops *ops = NULL;
    EXPECT_EQ_INT(policy_first_free_ops(&ops), -ENOSYS);
    return 0;
}

void suite_policy(void)
{
    RUN(test_policy_stub);
}
