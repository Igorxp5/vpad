/* slot.h - slot manager owning the virtual pads. Public interface only.
 * Skeleton: implemented in M1/M2. */
#ifndef VPAD_SLOT_H
#define VPAD_SLOT_H

#include "config.h"
#include "sink.h"
#include "source.h"

struct vpad_slot {
    struct vpad_slot_config cfg;
    struct sink *pad;                  /* virtual pad owned by this slot */
    struct source *bound;              /* bound physical source, NULL if free */
};

struct slot_manager {
    struct vpad_slot slots[VPAD_MAX_SLOTS];
    uint32_t n_slots;
};

/* Creates the configured pads in slot order (M1). -ENOSYS until then. */
int slot_manager_init(struct slot_manager *sm, const struct vpad_config *cfg);

/* Lowest slot index (1-based) with no bound source (M2). */
int slot_first_free(const struct slot_manager *sm, uint32_t *out_index);

/* Clears a binding and emits neutral state (M2). */
int slot_unbind(struct slot_manager *sm, uint32_t index);

#endif /* VPAD_SLOT_H */
