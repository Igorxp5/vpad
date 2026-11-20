/* test_ff.c - force feedback module contract: skeleton returns -ENOSYS.
 * Real FF tests arrive with M4. */
#include "ff.h"
#include "test.h"

#include <errno.h>

static int test_ff_stub(void)
{
    struct ff_request req = {0u, 0u, 0u, false};
    struct source src;
    EXPECT_EQ_INT(ff_translate(&req, &src), -ENOSYS);
    return 0;
}

void suite_ff(void)
{
    RUN(test_ff_stub);
}
