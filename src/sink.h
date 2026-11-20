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

/* Opaque FF control request handed to the sink backend (M4). */
struct ff_request;

struct sink_ops {
    int (*create)(struct sink *snk, const struct sink_config *cfg);
    int (*emit)(struct sink *snk, const struct gamepad_state *state);
    int (*handle_ff)(struct sink *snk, struct ff_request *req);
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

#endif /* VPAD_SINK_H */
