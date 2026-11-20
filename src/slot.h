/* slot.h - slot manager owning the virtual pads. Public interface only.
 * Pad creation/shutdown implemented in M1; binding arrives in M2. */
#ifndef VPAD_SLOT_H
#define VPAD_SLOT_H

#include "config.h"
#include "ff.h"
#include "sink.h"
#include "source.h"

struct vpad_slot {
    struct vpad_slot_config cfg;
    struct sink *pad;                  /* virtual pad owned by this slot */
    struct source *bound;              /* bound physical source, NULL if free */
    struct ff_bridge ff;               /* pad-side FF effect table (M4) */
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

/* Lowest slot with no bound source (M2). out_index is 1-based, matching
 * the [slotN] numbering. Returns 0, -ENOSPC when all slots are taken, or
 * -EINVAL for invalid arguments. */
int slot_first_free(const struct slot_manager *sm, uint32_t *out_index);

/* Binds a source to a slot (M2). index is 1-based. Returns 0, -EBUSY when
 * the slot already has a source, or -EINVAL. */
int slot_bind(struct slot_manager *sm, uint32_t index, struct source *src);

/* Clears a binding and emits the neutral state to the pad (M2); the pad
 * itself persists (§5.3). index is 1-based. Returns 0 or a negative errno
 * (-ENOENT when the slot is not bound, -EINVAL for invalid arguments). */
int slot_unbind(struct slot_manager *sm, uint32_t index);

/* 0-based index of the slot bound to src, or -1 (M2). */
int slot_find_by_source(const struct slot_manager *sm,
                        const struct source *src);

/* Emits one full state report to the pad of a slot (M2). index is
 * 1-based. Returns 0 or a negative errno. */
int slot_emit_state(const struct slot_manager *sm, uint32_t index,
                    const struct gamepad_state *state);

/* Force feedback plumbing (M4). slot_ff_fd returns the pad backend's
 * readable FF control fd, or -1 when there is none; the daemon polls it.
 * slot_service_ff drains the pending FF control events on the slot's pad
 * and applies them to the slot's bridge. index is 1-based. Returns the
 * number of events consumed (>= 0) or a negative errno. */
int slot_ff_fd(const struct slot_manager *sm, uint32_t index);
int slot_service_ff(struct slot_manager *sm, uint32_t index);

#endif /* VPAD_SLOT_H */
