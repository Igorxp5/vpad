/* source.h - abstract physical input source. Public interface only.
 * Implemented in M2; the evdev backend lives in source_evdev.h. */
#ifndef VPAD_SOURCE_H
#define VPAD_SOURCE_H

#include <limits.h>
#include <stdint.h>

/* Bit positions inside gamepad_state.buttons. The sink backend maps each
 * bit to its fixed evdev code (docs/ARCHITECTURE.md §5.2). */
enum vpad_button_bit {
    VPAD_BTN_SOUTH = 0,                  /* Xbox A */
    VPAD_BTN_EAST,                       /* Xbox B */
    VPAD_BTN_NORTH,                      /* Xbox X */
    VPAD_BTN_WEST,                       /* Xbox Y */
    VPAD_BTN_TL,                         /* left bumper */
    VPAD_BTN_TR,                         /* right bumper */
    VPAD_BTN_SELECT,                     /* back */
    VPAD_BTN_START,
    VPAD_BTN_MODE,                       /* guide */
    VPAD_BTN_THUMBL,
    VPAD_BTN_THUMBR,
    VPAD_BTN_COUNT
};

/* Normalized, layout-independent gamepad state (docs/ARCHITECTURE.md §3.4). */
struct gamepad_state {
    uint32_t buttons;
    int16_t lx, ly;
    int16_t rx, ry;
    uint8_t lt, rt;
    int8_t hat_x, hat_y;
    /* Future: accel/gyro, touchpad, battery. */
};

struct source;

struct source_ops {
    int (*open)(struct source *src, const char *path);
    /* Decodes one read() of evdev events into src->state. Returns the
     * number of complete SYN_REPORT batches consumed (>= 0), or negative
     * errno (-EAGAIN when nothing was available, -ENODEV when the source
     * disappeared). */
    int (*read)(struct source *src, struct gamepad_state *out);
    int (*set_rumble)(struct source *src, uint16_t strong, uint16_t weak);
    void (*close)(struct source *src);
};

struct source {
    const struct source_ops *ops;
    char path[PATH_MAX];
    char name[64];
    struct gamepad_state state;        /* last decoded state, neutral at start */
    void *impl;                        /* backend-private data */
};

/* Dispatchers on src->ops (M2). Return 0 or negative errno; read() returns
 * the number of completed batches (>= 0) or negative errno. */
int source_open(struct source *src, const char *path);
int source_read(struct source *src, struct gamepad_state *out);
int source_set_rumble(struct source *src, uint16_t strong, uint16_t weak);
void source_close(struct source *src);

/* Fills state with the neutral pose (all zeros). Implemented now. */
void gamepad_state_neutral(struct gamepad_state *state);

#endif /* VPAD_SOURCE_H */
