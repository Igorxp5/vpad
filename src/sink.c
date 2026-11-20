/* sink.c - sink dispatchers (skeleton, M1). */
#include "sink.h"

#include <errno.h>

int sink_create(struct sink *snk, const struct sink_config *cfg)
{
    (void)snk;
    (void)cfg;
    /* Implemented in M1. */
    return -ENOSYS;
}

int sink_emit(const struct sink *snk, const struct gamepad_state *state)
{
    (void)snk;
    (void)state;
    return -ENOSYS;
}

void sink_destroy(struct sink *snk)
{
    (void)snk;
}
