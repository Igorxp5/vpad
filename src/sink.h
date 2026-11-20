/* sink.h - abstract output device. Public interface only.
 * Skeleton: implemented in M1. */
#ifndef VPAD_SINK_H
#define VPAD_SINK_H

#include "source.h"

#include <stddef.h>
#include <stdint.h>

/* Virtual pad identity and capabilities (docs/ARCHITECTURE.md §5). */
struct sink_config {
    uint16_t vendor;                   /* 0x045e */
    uint16_t product;                  /* 0x028e, never offset */
    uint16_t version;                  /* 0x0114 + slot index */
    char name[64];                     /* "v-pad Slot N" */
    char phys[64];                     /* "vpad/slotN" */
    const char *device_node;           /* backend node override, e.g.
                                        * /dev/uinput; NULL = backend default */
};

struct sink;

/* Force feedback bridge state (ff.h, M4); opaque here. */
struct ff_bridge;

struct sink_ops {
    int (*create)(struct sink *snk, const struct sink_config *cfg);
    int (*emit)(struct sink *snk, const struct gamepad_state *state);
    /* Force feedback control plumbing (M4, docs/ARCHITECTURE.md §5.5):
     * ff_fd is the readable control fd the daemon polls (-1 when the
     * backend has none); service_ff drains pending FF control events
     * (UI_FF_UPLOAD / UI_FF_ERASE) and play events, answers every
     * request the kernel queued, and updates the slot's bridge. Both
     * may be NULL. */
    int (*ff_fd)(const struct sink *snk);
    int (*service_ff)(struct sink *snk, struct ff_bridge *bridge);
    void (*destroy)(struct sink *snk);
};

struct sink {
    const struct sink_ops *ops;
    void *impl;                        /* backend-private data */
};

/* Backend factory descriptor: tells the slot manager how to allocate and
 * create one sink object (M1). */
struct sink_backend {
    const struct sink_ops *ops;
    size_t object_size;                /* sizeof the backend sink object,
                                        * must be >= sizeof(struct sink) */
};

/* Dispatchers (M1). Return 0 or negative errno. */
int sink_create(struct sink *snk, const struct sink_config *cfg);
int sink_emit(const struct sink *snk, const struct gamepad_state *state);
void sink_destroy(struct sink *snk);

/* FF dispatchers (M4). sink_ff_fd returns the control fd or -1 when the
 * backend has none; sink_service_ff returns the number of events
 * consumed (>= 0) or negative errno. */
int sink_ff_fd(const struct sink *snk);
int sink_service_ff(struct sink *snk, struct ff_bridge *bridge);

#endif /* VPAD_SINK_H */
