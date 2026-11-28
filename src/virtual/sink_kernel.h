/* sink_kernel.h - persistent kernel-sink output backend (M5).
 * Public interface only. Backends the pads owned by the vpad_ctl kernel
 * module (src/kernel/vpad_ctl.c): they survive daemon restarts. Optional:
 * normal operation uses the uinput backend (docs/ARCHITECTURE.md §5.6). */
#ifndef VPAD_SINK_KERNEL_H
#define VPAD_SINK_KERNEL_H

#include "virtual/sink.h"
#include "vpad_ctl_uapi.h"

#include <stdbool.h>

/* Default control node of the vpad_ctl module. */
#define VPAD_SINK_KERNEL_DEFAULT_PATH "/dev/vpad-ctl"

struct sink_kernel {
    struct sink base;
    int fd;                            /* control fd, -1 when not created */
    bool created;                      /* CREATE was accepted by the module */
    unsigned char slot;                /* 1-based slot, from the phys id */
    char name[64];                     /* copy of the pad name, for logs */
};

/* Prepares the backend object: sets ops and an uncreated state (fd = -1).
 * Returns 0 or negative errno. */
int sink_kernel_init(struct sink_kernel *snk);

/* Test seam: drive the protocol over an already-open control fd (the
 * module's node cannot be reopened through procfs). Writes the CREATE
 * record, then applies the provided CREATE_RESULT instead of waiting for
 * the module's answer. Takes ownership of fd on success.
 * Returns 0 or negative errno. Unit tests only. */
int sink_kernel_create_on_fd(struct sink_kernel *snk, int fd,
                             const struct sink_config *cfg,
                             const struct vpad_ctl_create_result *create_result);

/* The kernel-sink backend factory for the slot manager (uses the default
 * /dev/vpad-ctl node unless sink_config.device_node overrides it). */
extern const struct sink_backend sink_kernel_backend;

#endif /* VPAD_SINK_KERNEL_H */
