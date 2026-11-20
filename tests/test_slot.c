/* test_slot.c - slot manager contract: skeleton returns -ENOSYS.
 * Real slot tests arrive with M1/M2. */
#include "slot.h"
#include "test.h"

#include <errno.h>

static int test_slot_stubs(void)
{
    struct slot_manager sm;
    struct vpad_config cfg;
    config_set_defaults(&cfg);
    uint32_t idx = 0;
    EXPECT_EQ_INT(slot_manager_init(&sm, &cfg), -ENOSYS);
    EXPECT_EQ_INT(slot_first_free(&sm, &idx), -ENOSYS);
    EXPECT_EQ_INT(slot_unbind(&sm, 1u), -ENOSYS);
    return 0;
}

void suite_slot(void)
{
    RUN(test_slot_stubs);
}
