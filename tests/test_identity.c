/* test_identity.c - identity module contract: skeleton returns -ENOSYS.
 * Real identity tests arrive with M2/M3. */
#include "identity.h"
#include "test.h"

#include <errno.h>

static int test_identity_stubs(void)
{
    struct vpad_identity id;
    EXPECT_EQ_INT(identity_build(&id, "/dev/input/event0"), -ENOSYS);
    EXPECT_EQ_INT(identity_parse("vidpid:045e:028e", &id), -ENOSYS);
    return 0;
}

void suite_identity(void)
{
    RUN(test_identity_stubs);
}
