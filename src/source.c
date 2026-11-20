/* source.c - source dispatchers (skeleton, M2). */
#include "source.h"

#include <errno.h>
#include <string.h>

void gamepad_state_neutral(struct gamepad_state *state)
{
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

int source_open(struct source *src, const char *path)
{
    (void)src;
    (void)path;
    /* Backends and dispatch arrive in M2. */
    return -ENOSYS;
}

int source_read(struct source *src, struct gamepad_state *out)
{
    (void)src;
    (void)out;
    return -ENOSYS;
}

int source_set_rumble(struct source *src, uint16_t strong, uint16_t weak)
{
    (void)src;
    (void)strong;
    (void)weak;
    return -ENOSYS;
}

void source_close(struct source *src)
{
    (void)src;
}
