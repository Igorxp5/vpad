/* source_evdev.h - evdev physical source backend. Public interface only.
 * Skeleton: implemented in M2. */
#ifndef VPAD_SOURCE_EVDEV_H
#define VPAD_SOURCE_EVDEV_H

#include "source.h"

#include <stdbool.h>

struct source_evdev {
    struct source base;
    int fd;                            /* evdev fd, -1 when closed */
    bool grabbed;
    bool dropped;                      /* saw SYN_DROPPED, resync pending */
};

/* Prepares an evdev source object (does not open the device yet).
 * Returns 0 or negative errno; -ENOSYS until M2. */
int source_evdev_init(struct source_evdev *src, const char *devnode);

#endif /* VPAD_SOURCE_EVDEV_H */
