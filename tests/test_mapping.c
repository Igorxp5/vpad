/* test_mapping.c - mapping module contract: skeleton returns -ENOSYS.
 * Real mapping tests arrive with M3. */
#include "mapping.h"
#include "test.h"

#include <errno.h>

static int test_mapping_stubs(void)
{
    struct mapping_profile prof;
    struct gamepad_state state;
    gamepad_state_neutral(&state);
    EXPECT_EQ_INT(mapping_profile_load(&prof, "xbox360"), -ENOSYS);
    EXPECT_EQ_INT(mapping_apply(&prof, 300u, 1, &state), -ENOSYS);
    return 0;
}

void suite_mapping(void)
{
    RUN(test_mapping_stubs);
}
