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

/* Advance past the current control without a mapping. Returns 0 or
 * -ENOBUFS when done. */
int wizard_skip(struct vpad_wizard *w);

/* Roll back to the previous control so it can be recorded again. Its
 * recorded press and skip flag are discarded. Returns 0, or -EINVAL when
 * already at the first control (nothing changes). */
int wizard_back(struct vpad_wizard *w);

/* Record a press for the current control. The code must have a symbolic
 * evdev name and must not already be mapped to another control. Returns
 * 0, -EEXIST on a duplicate-code collision, -EINVAL for an unnamed code
 * or -ENOBUFS when done. */
int wizard_record(struct vpad_wizard *w, uint8_t ev_type, uint16_t code);

/* Rendered `[profile:...]` body: line 0 is the match line, then one
 * `key = CODE` line per recorded control. */
size_t wizard_line_count(const struct vpad_wizard *w);
/* Render line i (0 <= i < wizard_line_count) into dst. Returns the line
 * length or -EINVAL / -ERANGE. */
int wizard_line(const struct vpad_wizard *w, size_t i, char *dst,
                size_t dst_size);

/* Blocking seam: read input_event structs from fd until one is a press
 * (EV_KEY value 1, EV_ABS value != 0) and report it. Returns 0, -EIO on
 * EOF or read error. */
int wizard_wait_press(int fd, struct wiz_press *out);

#endif /* VPAD_CLI_WIZARD_H */
