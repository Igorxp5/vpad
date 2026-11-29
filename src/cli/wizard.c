/* wizard.c - interactive profile-mapping wizard state machine for
 * `vpad map` (docs/ARCHITECTURE.md §12.5).
 *
 * The wizard walks every virtual control in config-key order. For each
 * control the CLI prompts, then feeds this state machine either a skip
 * command, a recorded press (from wizard_wait_press on the physical
 * device) or a cancel. Rendering produces the `[profile:...]` body: a
 * match line for the target unit plus one `key = CODE` line per recorded
 * control, using the canonical symbolic evdev names of the mapping
 * module so the result always parses back with config_load_file(). */
#include "cli/wizard.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

#include "physical/mapping.h"

struct wiz_control {
    enum vpad_control_id id;
    const char *key;
    const char *label;
};

/* Data-driven walk order and prompt texts (docs/ARCHITECTURE.md §4.3
 * control keys). */
static const struct wiz_control wiz_controls[] = {
    { VCTRL_A,          "a",          "A button" },
    { VCTRL_B,          "b",          "B button" },
    { VCTRL_X,          "x",          "X button" },
    { VCTRL_Y,          "y",          "Y button" },
    { VCTRL_LB,         "lb",         "left bumper (LB)" },
    { VCTRL_RB,         "rb",         "right bumper (RB)" },
    { VCTRL_BACK,       "back",       "Back/Select button" },
    { VCTRL_START,      "start",      "Start button" },
    { VCTRL_GUIDE,      "guide",      "Guide/Xbox button" },
    { VCTRL_LS,         "ls",         "left stick press (L3)" },
    { VCTRL_RS,         "rs",         "right stick press (R3)" },
    { VCTRL_DPAD_UP,    "dpad_up",    "D-pad up" },
    { VCTRL_DPAD_DOWN,  "dpad_down",  "D-pad down" },
    { VCTRL_DPAD_LEFT,  "dpad_left",  "D-pad left" },
    { VCTRL_DPAD_RIGHT, "dpad_right", "D-pad right" },
    { VCTRL_LEFT_X,     "left_x",     "left stick X axis (move it)" },
    { VCTRL_LEFT_Y,     "left_y",     "left stick Y axis (move it)" },
    { VCTRL_RIGHT_X,    "right_x",    "right stick X axis (move it)" },
    { VCTRL_RIGHT_Y,    "right_y",    "right stick Y axis (move it)" },
    { VCTRL_LT,         "lt",         "left analog trigger (pull it)" },
    { VCTRL_RT,         "rt",         "right analog trigger (pull it)" },
    { VCTRL_LT_BUTTON,  "lt_button",  "left trigger digital button" },
    { VCTRL_RT_BUTTON,  "rt_button",  "right trigger digital button" },
};

#define WIZ_CONTROL_COUNT \
    (sizeof(wiz_controls) / sizeof(wiz_controls[0]))

void wizard_init(struct vpad_wizard *w, const char *name,
                 const char *device_key)
{
    memset(w, 0, sizeof(*w));
    snprintf(w->name, sizeof(w->name), "%s", name);
    snprintf(w->device_key, sizeof(w->device_key), "%s", device_key);
    w->index = 0u;
}

bool wizard_done(const struct vpad_wizard *w)
{
    return w->index >= WIZ_CONTROL_COUNT;
}

const char *wizard_control_key(enum vpad_control_id ctrl)
{
    for (size_t i = 0; i < WIZ_CONTROL_COUNT; i++) {
        if (wiz_controls[i].id == ctrl) {
            return wiz_controls[i].key;
        }
    }
    return "?";
}

const char *wizard_control_label(enum vpad_control_id ctrl)
{
    for (size_t i = 0; i < WIZ_CONTROL_COUNT; i++) {
        if (wiz_controls[i].id == ctrl) {
            return wiz_controls[i].label;
        }
    }
    return "unknown control";
}

enum vpad_control_id wizard_current(const struct vpad_wizard *w)
{
    if (w->index >= WIZ_CONTROL_COUNT) {
        return VCTRL_COUNT;
    }
    return wiz_controls[w->index].id;
}

/* True when control c has a recorded press; controls the wizard never
 * visited (walk not finished) count as unmapped. */
static bool wiz_mapped(const struct vpad_wizard *w, size_t c)
{
    return c < w->index && !w->skipped[c];
}

/* Control classes and the axis-sourced d-pad direction, mirroring the
 * config grammar (docs/ARCHITECTURE.md §4.3). An axis-sourced d-pad
 * control must carry its natural polarity; a plain button sourced from an
 * axis must carry an explicit ±1; sticks, analog triggers and digital
 * trigger buttons take no polarity at all. */
static bool wiz_is_hat(enum vpad_control_id id)
{
    return id >= VCTRL_DPAD_UP && id <= VCTRL_DPAD_RIGHT;
}

static bool wiz_is_stick(enum vpad_control_id id)
{
    return id >= VCTRL_LEFT_X && id <= VCTRL_RIGHT_Y;
}

static bool wiz_is_trigger(enum vpad_control_id id)
{
    return id == VCTRL_LT || id == VCTRL_RT;
}

static bool wiz_is_trigger_button(enum vpad_control_id id)
{
    return id == VCTRL_LT_BUTTON || id == VCTRL_RT_BUTTON;
}

/* True when an axis-sourced control may (and for EV_ABS must) carry a
 * polarity token: a hat or a plain button. */
static bool wiz_abs_polarity_allowed(enum vpad_control_id id)
{
    return !wiz_is_stick(id) && !wiz_is_trigger(id) &&
           !wiz_is_trigger_button(id);
}

static int wiz_hat_natural_polarity(enum vpad_control_id id)
{
    switch (id) {
    case VCTRL_DPAD_UP:    return -1;
    case VCTRL_DPAD_DOWN:  return 1;
    case VCTRL_DPAD_LEFT:  return -1;
    case VCTRL_DPAD_RIGHT: return 1;
    default:               return 0;
    }
}

int wizard_skip(struct vpad_wizard *w)
{
    if (w->index >= WIZ_CONTROL_COUNT) {
        return -ENOBUFS;
    }
    w->skipped[w->index] = true;
    w->index++;
    return 0;
}

int wizard_back(struct vpad_wizard *w)
{
    if (w->index == 0u) {
        return -EINVAL;
    }
    w->index--;
    w->skipped[w->index] = false;
    memset(&w->press[w->index], 0, sizeof(w->press[w->index]));
    return 0;
}

bool wizard_axis_polarity_used(enum vpad_control_id ctrl)
{
    return wiz_abs_polarity_allowed(ctrl);
}

int wizard_record(struct vpad_wizard *w, uint8_t ev_type, uint16_t code,
                  int8_t polarity)
{
    if (w->index >= WIZ_CONTROL_COUNT) {
        return -ENOBUFS;
    }
    if (mapping_code_name(ev_type, code) == NULL) {
        return -EINVAL;
    }
    enum vpad_control_id ctrl = wiz_controls[w->index].id;
    if (ev_type == EV_ABS && wiz_abs_polarity_allowed(ctrl)) {
        /* The config grammar needs an explicit ±1 here and, for a d-pad
         * direction, the polarity must be the natural one. */
        if (polarity != -1 && polarity != 1) {
            return -EINVAL;
        }
        if (wiz_is_hat(ctrl) &&
            polarity != (int8_t)wiz_hat_natural_polarity(ctrl)) {
            return -EINVAL;
        }
    }
    /* Normalize the recorded polarity to what the config grammar stores:
     * only an axis-sourced hat or plain button keeps a sign; everything
     * else is polarity-less. This keeps collision detection aligned with
     * the parser's (ev_type, code, polarity) rule. */
    int8_t eff = (ev_type == EV_ABS && wiz_abs_polarity_allowed(ctrl))
                     ? polarity
                     : 0;
    for (uint32_t i = 0u; i < w->index; i++) {
        if (wiz_mapped(w, i) && w->press[i].ev_type == ev_type &&
            w->press[i].code == code && w->press[i].polarity == eff) {
            return -EEXIST;
        }
    }
    w->press[w->index].ev_type = ev_type;
    w->press[w->index].code = code;
    w->press[w->index].polarity = eff;
    w->index++;
    return 0;
}

size_t wizard_line_count(const struct vpad_wizard *w)
{
    size_t n = 1u; /* match line */
    for (size_t i = 0u; i < WIZ_CONTROL_COUNT; i++) {
        if (wiz_mapped(w, i)) {
            n++;
        }
    }
    return n;
}

int wizard_line(const struct vpad_wizard *w, size_t i, char *dst,
                size_t dst_size)
{
    if (i >= wizard_line_count(w)) {
        return -EINVAL;
    }
    int written;
    if (i == 0u) {
        written = snprintf(dst, dst_size, "match = %s", w->device_key);
    } else {
        size_t seen = 0u;
        size_t ctrl = 0u;
        for (size_t c = 0u; c < WIZ_CONTROL_COUNT; c++) {
            if (!wiz_mapped(w, c)) {
                continue;
            }
            seen++;
            if (seen == i) {
                ctrl = c;
                break;
            }
        }
        const char *sym = mapping_code_name(w->press[ctrl].ev_type,
                                            w->press[ctrl].code);
        if (sym == NULL) {
            return -EINVAL;
        }
        enum vpad_control_id cid = wiz_controls[ctrl].id;
        if (w->press[ctrl].ev_type == EV_ABS && wiz_abs_polarity_allowed(cid)) {
            /* The config grammar spells the token ":-1" / ":1" (no '+'). */
            written = snprintf(dst, dst_size, "%s = %s:%d",
                               wiz_controls[ctrl].key, sym,
                               (int)w->press[ctrl].polarity);
        } else {
            written = snprintf(dst, dst_size, "%s = %s", wiz_controls[ctrl].key,
                               sym);
        }
    }
    if (written < 0 || (size_t)written >= dst_size) {
        return -ERANGE;
    }
    return written;
}

int wizard_wait_press(int fd, struct wiz_press *out)
{
    for (;;) {
        struct input_event ev;
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n < 0) {
            int err = errno;
            if (err == EINTR) {
                continue;
            }
            if (err == EAGAIN || err == EWOULDBLOCK) {
                return -EAGAIN; /* drained: no press queued */
            }
            return -EIO;
        }
        if (n == 0) {
            return -EIO; /* device gone */
        }
        if (n != (ssize_t)sizeof(ev)) {
            return -EIO;
        }
        if (ev.type == EV_KEY && ev.value == 1) {
            out->ev_type = EV_KEY;
            out->code = ev.code;
            out->polarity = 0;
            return 0;
        }
        if (ev.type == EV_ABS && ev.value != 0) {
            out->ev_type = EV_ABS;
            out->code = ev.code;
            out->polarity = (ev.value < 0) ? -1 : 1;
            return 0;
        }
    }
}
