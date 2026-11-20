/* source_evdev.c - evdev backend (skeleton, M2). */
#include "source_evdev.h"

#include <errno.h>

int source_evdev_init(struct source_evdev *src, const char *devnode)
{
    (void)src;
    (void)devnode;
    /* Implemented in M2: open, EVIOCGRAB, clock id, capabilities. */
    return -ENOSYS;
}
