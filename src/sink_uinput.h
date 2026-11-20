/* sink_uinput.h - uinput output backend. Public interface only.
 * Skeleton: implemented in M1; FF callbacks in M4. */
#ifndef VPAD_SINK_UINPUT_H
#define VPAD_SINK_UINPUT_H

#include "sink.h"

struct sink_uinput {
    struct sink base;
    int fd;                            /* uinput fd, -1 when not created */
};

/* Prepares the backend object (device creation happens in M1).
 * Returns 0 or negative errno; -ENOSYS until M1. */
int sink_uinput_init(struct sink_uinput *snk);

#endif /* VPAD_SINK_UINPUT_H */
