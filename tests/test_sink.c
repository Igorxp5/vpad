/* test_sink.c - sink module contract: skeletons return -ENOSYS.
 * Real sink/uinput tests arrive with M1. */
#include "sink.h"
#include "sink_uinput.h"
#include "test.h"

#include <errno.h>

static int test_sink_stubs(void)
{
    struct sink snk;
    struct sink_uinput su;
    struct sink_config cfg = {0x045e, 0x028e, 0x0114, "v-pad Slot 1", "vpad/slot1"};
    struct gamepad_state state;
    gamepad_state_neutral(&state);
    EXPECT_EQ_INT(sink_uinput_init(&su), -ENOSYS);
    EXPECT_EQ_INT(sink_create(&snk, &cfg), -ENOSYS);
    EXPECT_EQ_INT(sink_emit(&snk, &state), -ENOSYS);
    sink_destroy(&snk);
    return 0;
}

void suite_sink(void)
{
    RUN(test_sink_stubs);
}
