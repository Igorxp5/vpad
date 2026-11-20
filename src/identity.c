/* identity.c - composite identity (skeleton, M2/M3). */
#include "identity.h"

#include <errno.h>

int identity_build(struct vpad_identity *out, const char *devnode)
{
    (void)out;
    (void)devnode;
    /* Implemented in M2 (udev/evdev enumeration). */
    return -ENOSYS;
}

int identity_parse(const char *text, struct vpad_identity *out)
{
    (void)text;
    (void)out;
    /* Implemented in M3 (device section matching). */
    return -ENOSYS;
}
