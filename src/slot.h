/* slot.h - slot manager owning the virtual pads. Public interface only.
 * Pad creation/shutdown implemented in M1; binding arrives in M2. */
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

/* Creates the pads through an explicit backend (M1). Pads are created in
 * slot order; each gets identity 045e:028e, version 0x0114 + slot index,
 * name "v-pad Slot N", phys "vpad/slotN" (docs/ARCHITECTURE.md §5.1).
 * device_node optionally overrides the backend device node (NULL =
 * backend default). On any creation failure, already-created pads are
 * destroyed and all slot pad pointers are NULL. Returns 0 or negative
 * errno. */
int slot_manager_init_backend(struct slot_manager *sm,
                              const struct vpad_config *cfg,
                              const struct sink_backend *backend,
                              const char *device_node);

/* Convenience wrapper using the uinput backend and the default
 * /dev/uinput node. */
int slot_manager_init(struct slot_manager *sm, const struct vpad_config *cfg);

/* Emits the full neutral state (all buttons up, axes centered) on every
 * pad; used for the startup baseline. Returns 0 or the first error. */
int slot_manager_emit_neutral(const struct slot_manager *sm);

/* Destroys all pads (UI_DEV_DESTROY for uinput) in reverse slot order and
 * frees the sink objects. Safe to call on a never-initialized or partially
 * initialized manager. */
void slot_manager_shutdown(struct slot_manager *sm);

/* Lowest slot index (1-based) with no bound source (M2). */
int slot_first_free(const struct slot_manager *sm, uint32_t *out_index);

/* Clears a binding and emits neutral state (M2). */
int slot_unbind(struct slot_manager *sm, uint32_t index);

#endif /* VPAD_SLOT_H */
