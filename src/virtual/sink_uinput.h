/* sink_uinput.h - uinput output backend. Public interface only.
 * Device creation and the FF control-event servicing
 * (UI_FF_UPLOAD/UI_FF_ERASE, docs/ARCHITECTURE.md §5.5) are implemented. */
#ifndef VPAD_SINK_UINPUT_H
#define VPAD_SINK_UINPUT_H

#include "virtual/sink.h"

#include <stdbool.h>

/* Default kernel misc node used to create virtual devices. */
#define VPAD_UINPUT_DEFAULT_PATH "/dev/uinput"

struct sink_uinput {
    struct sink base;
    int fd;                            /* uinput fd, -1 when not created */
    bool created;                      /* UI_DEV_CREATE succeeded */
    char name[64];                     /* copy of the pad name, for logs */
};

/* Prepares the backend object: sets ops and an uncreated state (fd = -1).
 * Returns 0 or negative errno. Actual device creation happens through
 * sink_create(). */
int sink_uinput_init(struct sink_uinput *snk);

/* The uinput backend factory for the slot manager (uses the default
 * /dev/uinput node unless sink_config.device_node overrides it). */
extern const struct sink_backend sink_uinput_backend;

#endif /* VPAD_SINK_UINPUT_H */
