/* source.h - abstract physical input source. Public interface only.
 * Implemented; the evdev backend lives in source_evdev.h. */
#ifndef VPAD_SOURCE_H
#define VPAD_SOURCE_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include <linux/input.h>                   /* struct ff_effect (FF bridge) */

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

/* Physical force feedback capabilities, read from EVIOCGBIT(EV_FF)
 * during the evdev probe. They drive the FF fallback translation in ff.c
 * (docs/ARCHITECTURE.md §5.5). */
struct source_ff_caps {
    bool has_ff;                       /* device advertises EV_FF at all */
    bool has_rumble;                   /* FF_RUMBLE */
    bool has_constant;                 /* FF_CONSTANT */
    bool has_sine;                     /* FF_PERIODIC + FF_SINE waveform */
};

struct source;

struct source_ops {
    int (*open)(struct source *src, const char *path);
    /* Decodes one read() of evdev events into src->state. Returns the
     * number of complete SYN_REPORT batches consumed (>= 0), or negative
     * errno (-EAGAIN when nothing was available, -ENODEV when the source
     * disappeared). */
    int (*read)(struct source *src, struct gamepad_state *out);
    /* Force feedback (docs/ARCHITECTURE.md §5.5). ff_upload stores a
     * copy of effect (effect->id is ignored; the backend assigns one) on
     * the physical device and returns the assigned id through out_id;
     * ff_erase and ff_play act on that id. Any of the three may be NULL
     * on backends without FF support. */
    int (*ff_upload)(struct source *src, const struct ff_effect *effect,
                     int16_t *out_id);
    int (*ff_erase)(struct source *src, int16_t effect_id);
    int (*ff_play)(struct source *src, int16_t effect_id, bool on);
    /* Temporarily releases exclusive access (EVIOCGRAB 0) so another
     * process - notably `vpad map` - can grab the device, without
     * closing it or dropping the slot binding; resume() re-grabs and
     * resyncs the decoded state. Used by the daemon's map-lease
     * handshake (docs/ARCHITECTURE.md §4.6). Either may be NULL
     * (dispatcher returns -ENOTSUP). */
    int (*suspend)(struct source *src);
    int (*resume)(struct source *src);
    void (*close)(struct source *src);
};

struct source {
    const struct source_ops *ops;
    char path[PATH_MAX];
    char name[64];
    struct gamepad_state state;        /* last decoded state, neutral at start */
    struct source_ff_caps ff;          /* capability view, filled at open */
    void *impl;                        /* backend-private data */
};

/* Dispatchers on src->ops. Return 0 or negative errno; read() returns
 * the number of completed batches (>= 0) or negative errno. The FF
 * dispatchers return -ENOTSUP when the backend lacks the operation. */
int source_open(struct source *src, const char *path);
int source_read(struct source *src, struct gamepad_state *out);
int source_ff_upload(struct source *src, const struct ff_effect *effect,
                     int16_t *out_id);
int source_ff_erase(struct source *src, int16_t effect_id);
int source_ff_play(struct source *src, int16_t effect_id, bool on);
/* Map-lease helpers (docs/ARCHITECTURE.md §4.6): suspend releases the
 * exclusive grab without closing the device; resume re-grabs, drains
 * buffered events and resyncs state. A missing operation is -ENOTSUP. */
int source_suspend(struct source *src);
int source_resume(struct source *src);
void source_close(struct source *src);

/* Fills state with the neutral pose (all zeros). Implemented now. */
void gamepad_state_neutral(struct gamepad_state *state);

#endif /* VPAD_SOURCE_H */
