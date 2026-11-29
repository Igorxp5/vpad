/* wizard.h - interactive profile-mapping wizard state machine for
 * `vpad map` (docs/ARCHITECTURE.md §12.5). The module is pure state plus
 * one fd reader seam (wizard_wait_press) so unit tests can drive it over
 * a pipe; the CLI owns prompts, stdin commands and timeouts.
 * Public interface only. */
#ifndef VPAD_CLI_WIZARD_H
#define VPAD_CLI_WIZARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config/config.h"
#include "virtual/identity.h"

struct wiz_press {
    uint8_t ev_type;                   /* EV_KEY or EV_ABS */
    uint16_t code;
    int8_t  polarity;                  /* sign of the triggering value for
                                        * EV_ABS (-1 or +1); 0 for EV_KEY */
};

struct vpad_wizard {
    char name[VPAD_NAME_MAX];          /* profile name being built */
    char device_key[VPAD_IDENTITY_KEY_MAX]; /* attach key for [device] */
    uint32_t index;                    /* control being prompted */
    bool skipped[VCTRL_COUNT];
    struct wiz_press press[VCTRL_COUNT];
};

/* Start at the first control. */
void wizard_init(struct vpad_wizard *w, const char *name,
                 const char *device_key);

bool wizard_done(const struct vpad_wizard *w);

/* Lowercase config key ("left_x") and human label ("left stick X axis")
 * of a control; never NULL. */
const char *wizard_control_key(enum vpad_control_id ctrl);
const char *wizard_control_label(enum vpad_control_id ctrl);

/* The control currently being prompted (index == VCTRL_COUNT once
 * done). */
enum vpad_control_id wizard_current(const struct vpad_wizard *w);

/* True when an axis-sourced press on this control carries a polarity token
 * in the generated profile (an axis-sourced hat or plain button). Sticks,
 * analog triggers and digital trigger buttons do not. */
bool wizard_axis_polarity_used(enum vpad_control_id ctrl);

/* Advance past the current control without a mapping. Returns 0 or
 * -ENOBUFS when done. */
int wizard_skip(struct vpad_wizard *w);

/* Roll back to the previous control so it can be recorded again. Its
 * recorded press and skip flag are discarded. Returns 0, or -EINVAL when
 * already at the first control (nothing changes). */
int wizard_back(struct vpad_wizard *w);

/* Record a press for the current control. `polarity` is the sign of the
 * triggering value for an EV_ABS source (-1 or +1) and 0 for EV_KEY. The
 * code must have a symbolic evdev name, the code+direction must not
 * already be mapped to another control, and (for an axis-sourced d-pad
 * control) the sign must match the direction the control asks for.
 * Returns 0, -EEXIST on a duplicate (ev_type, code, polarity) collision,
 * -EINVAL for an unnamed code or a polarity the control cannot accept, or
 * -ENOBUFS when done. */
int wizard_record(struct vpad_wizard *w, uint8_t ev_type, uint16_t code,
                  int8_t polarity);

/* Rendered `[profile:...]` body: line 0 is the match line, then one
 * `key = CODE` line per recorded control. */
size_t wizard_line_count(const struct vpad_wizard *w);
/* Render line i (0 <= i < wizard_line_count) into dst. Returns the line
 * length or -EINVAL / -ERANGE. */
int wizard_line(const struct vpad_wizard *w, size_t i, char *dst,
                size_t dst_size);

/* Drain seam: read queued input_event structs from fd until one is a
 * press (EV_KEY value 1, EV_ABS value != 0) and report it. Benign
 * events (releases, EV_ABS to 0, EV_SYN, EV_MSC, autorepeats) are
 * discarded. The fd must be O_NONBLOCK: when the queue drains without a
 * press this returns without blocking, so the caller keeps polling and
 * stays responsive to stdin commands. Returns 0 on a press, -EAGAIN
 * when only benign events were queued, -EIO on EOF or read error. */
int wizard_wait_press(int fd, struct wiz_press *out);

#endif /* VPAD_CLI_WIZARD_H */
