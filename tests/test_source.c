/* test_source.c - source module: neutral state works now, backend
 * dispatchers return -ENOSYS until M2. */
#include "source.h"
#include "source_evdev.h"
#include "test.h"

#include <errno.h>

static int test_source_stubs(void)
{
    struct source src;
    struct source_evdev ev;
    struct gamepad_state state;
    EXPECT_EQ_INT(source_evdev_init(&ev, "/dev/input/event0"), -ENOSYS);
    EXPECT_EQ_INT(source_open(&src, "/dev/input/event0"), -ENOSYS);
    EXPECT_EQ_INT(source_read(&src, &state), -ENOSYS);
    EXPECT_EQ_INT(source_set_rumble(&src, 0u, 0u), -ENOSYS);
    source_close(&src);  /* must be safe on an uninitialized stub source */
    return 0;
}

static int test_source_neutral(void)
{
    struct gamepad_state state;
    state.buttons = 0xffffffffu;
    state.lx = 1;
    state.lt = 255u;
    state.hat_y = -1;
    gamepad_state_neutral(&state);
    EXPECT_EQ_INT(state.buttons, 0u);
    EXPECT_EQ_INT(state.lx, 0);
    EXPECT_EQ_INT(state.lt, 0u);
    EXPECT_EQ_INT(state.hat_y, 0);
    return 0;
}

void suite_source(void)
{
    RUN(test_source_stubs);
    RUN(test_source_neutral);
}
