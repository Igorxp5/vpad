/* slot.c - slot manager (pad creation/shutdown and binding). */
#include "binding/slot.h"
#include "virtual/sink_uinput.h"
#include "core/log.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Virtual pad identity (docs/ARCHITECTURE.md §5.1). Do not offset the
 * product ID; uniqueness comes from version and name. */
#define VPAD_ID_VENDOR       0x045eu
#define VPAD_ID_PRODUCT      0x028eu
#define VPAD_ID_VERSION_BASE 0x0114u

/* Builds the per-slot sink_config (§5.1). index is 0-based. */
static void slot_build_sink_config(struct sink_config *out, uint32_t index,
                                   const char *device_node)
{
    memset(out, 0, sizeof(*out));
    out->vendor = VPAD_ID_VENDOR;
    out->product = VPAD_ID_PRODUCT;
    out->version = (uint16_t)(VPAD_ID_VERSION_BASE + index);
    snprintf(out->name, sizeof(out->name), "vpad Slot %u", index + 1u);
    snprintf(out->phys, sizeof(out->phys), "vpad/slot%u", index + 1u);
    out->device_node = device_node;
}

int slot_manager_init_backend(struct slot_manager *sm,
                              const struct vpad_config *cfg,
                              const struct sink_backend *backend,
                              const char *device_node)
{
    if (sm == NULL || cfg == NULL || backend == NULL ||
        backend->ops == NULL || backend->ops->create == NULL ||
        backend->object_size < sizeof(struct sink)) {
        return -EINVAL;
    }
    if (cfg->slots == 0u || cfg->slots > VPAD_MAX_SLOTS) {
        return -EINVAL;
    }

    memset(sm, 0, sizeof(*sm));
    sm->n_slots = cfg->slots;

    for (uint32_t i = 0; i < sm->n_slots; i++) {
        sm->slots[i].cfg = cfg->slot[i];

        /* Sink objects are allocated once at startup; the event hot path
         * never allocates (AGENTS.md). */
        void *mem = calloc(1, backend->object_size);
        if (mem == NULL) {
            log_error("cannot allocate sink object for slot %u: %s",
                      i + 1u, strerror(errno));
            slot_manager_shutdown(sm);
            return -ENOMEM;
        }

        struct sink *pad = (struct sink *)mem;
        pad->ops = backend->ops;

        struct sink_config scfg;
        slot_build_sink_config(&scfg, i, device_node);

        int rc = backend->ops->create(pad, &scfg);
        if (rc != 0) {
            log_error("failed to create virtual pad for slot %u ('%s'): %s",
                      i + 1u, scfg.name, strerror(-rc));
            free(mem);
            slot_manager_shutdown(sm);
            return rc;
        }
        sm->slots[i].pad = pad;
        sm->slots[i].bound = NULL;
        ff_bridge_init(&sm->slots[i].ff);
    }
    return 0;
}

int slot_manager_init(struct slot_manager *sm, const struct vpad_config *cfg)
{
    return slot_manager_init_backend(sm, cfg, &sink_uinput_backend, NULL);
}

int slot_manager_emit_neutral(const struct slot_manager *sm)
{
    if (sm == NULL) {
        return -EINVAL;
    }
    struct gamepad_state state;
    gamepad_state_neutral(&state);

    int first_error = 0;
    for (uint32_t i = 0; i < sm->n_slots; i++) {
        const struct sink *pad = sm->slots[i].pad;
        if (pad == NULL) {
            continue;
        }
        int rc = sink_emit(pad, &state);
        if (rc != 0) {
            log_error("neutral state report on slot %u failed: %s",
                      i + 1u, strerror(-rc));
            if (first_error == 0) {
                first_error = rc;
            }
        }
    }
    if (first_error == 0) {
        log_info("emitted neutral state reports on %u pad(s)", sm->n_slots);
    }
    return first_error;
}

void slot_manager_shutdown(struct slot_manager *sm)
{
    if (sm == NULL) {
        return;
    }
    for (uint32_t i = sm->n_slots; i > 0u; i--) {
        struct sink *pad = sm->slots[i - 1u].pad;
        if (pad != NULL) {
            sm->slots[i - 1u].pad = NULL;
            sink_destroy(pad);
            free(pad);
        }
        sm->slots[i - 1u].bound = NULL;
    }
    sm->n_slots = 0u;
}

int slot_first_free(const struct slot_manager *sm, uint32_t *out_index)
{
    if (sm == NULL || out_index == NULL) {
        return -EINVAL;
    }
    for (uint32_t i = 0; i < sm->n_slots; i++) {
        if (sm->slots[i].bound == NULL) {
            *out_index = i + 1u;
            return 0;
        }
    }
    return -ENOSPC;
}

int slot_bind(struct slot_manager *sm, uint32_t index, struct source *src)
{
    if (sm == NULL || src == NULL) {
        return -EINVAL;
    }
    if (index == 0u || index > sm->n_slots) {
        return -EINVAL;
    }
    struct vpad_slot *slot = &sm->slots[index - 1u];
    if (slot->pad == NULL) {
        return -EINVAL;
    }
    if (slot->bound != NULL) {
        return -EBUSY;
    }
    slot->bound = src;
    ff_bridge_attach(&slot->ff, src);    /* fresh FF table per binding */
    log_info("slot %u bound to source '%s' (%s)", index, src->name, src->path);
    return 0;
}

int slot_unbind(struct slot_manager *sm, uint32_t index)
{
    if (sm == NULL) {
        return -EINVAL;
    }
    if (index == 0u || index > sm->n_slots) {
        return -EINVAL;
    }
    struct vpad_slot *slot = &sm->slots[index - 1u];
    if (slot->bound == NULL) {
        return -ENOENT;
    }
    struct source *src = slot->bound;
    slot->bound = NULL;

    /* Disconnect: every vpad-owned effect on this source is erased before
     * the binding is dropped (docs/ARCHITECTURE.md §5.5). The caller
     * must still hold the source open (close_source unbinds first). */
    ff_bridge_detach(&slot->ff);

    /* Disconnect: neutral state on the pad, pad persists (§5.3). */
    int rc = 0;
    if (slot->pad != NULL) {
        struct gamepad_state neutral;
        gamepad_state_neutral(&neutral);
        rc = sink_emit(slot->pad, &neutral);
        if (rc != 0) {
            log_error("neutral state report on slot %u after releasing "
                      "source '%s' failed: %s", index, src->name,
                      strerror(-rc));
        }
    }
    log_info("slot %u released source '%s'; emitted neutral state", index,
             src->name);
    return rc;
}

int slot_find_by_source(const struct slot_manager *sm,
                        const struct source *src)
{
    if (sm == NULL || src == NULL) {
        return -1;
    }
    for (uint32_t i = 0; i < sm->n_slots; i++) {
        if (sm->slots[i].bound == src) {
            return (int)i;
        }
    }
    return -1;
}

int slot_emit_state(const struct slot_manager *sm, uint32_t index,
                    const struct gamepad_state *state)
{
    if (sm == NULL || state == NULL) {
        return -EINVAL;
    }
    if (index == 0u || index > sm->n_slots) {
        return -EINVAL;
    }
    struct sink *pad = sm->slots[index - 1u].pad;
    if (pad == NULL) {
        return -EINVAL;
    }
    return sink_emit(pad, state);
}

int slot_ff_fd(const struct slot_manager *sm, uint32_t index)
{
    if (sm == NULL || index == 0u || index > sm->n_slots) {
        return -1;
    }
    const struct sink *pad = sm->slots[index - 1u].pad;
    if (pad == NULL) {
        return -1;
    }
    return sink_ff_fd(pad);
}

int slot_service_ff(struct slot_manager *sm, uint32_t index)
{
    if (sm == NULL || index == 0u || index > sm->n_slots) {
        return -EINVAL;
    }
    struct sink *pad = sm->slots[index - 1u].pad;
    if (pad == NULL) {
        return -EINVAL;
    }
    return sink_service_ff(pad, &sm->slots[index - 1u].ff);
}
