/* slot.c - slot manager (skeleton, M1/M2). */
#include "slot.h"

#include <errno.h>

int slot_manager_init(struct slot_manager *sm, const struct vpad_config *cfg)
{
    (void)sm;
    (void)cfg;
    /* Implemented in M1 (creates uinput pads in slot order). */
    return -ENOSYS;
}

int slot_first_free(const struct slot_manager *sm, uint32_t *out_index)
{
    (void)sm;
    (void)out_index;
    /* Implemented in M2 together with the first-free policy. */
    return -ENOSYS;
}

int slot_unbind(struct slot_manager *sm, uint32_t index)
{
    (void)sm;
    (void)index;
    return -ENOSYS;
}
