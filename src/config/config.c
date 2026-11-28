/* config.c - INI parser, validation and path resolution.
 *
 * Grammar (see docs/ARCHITECTURE.md §4):
 *   - Comments start with '#' or ';'; blank lines are ignored.
 *   - Sections: [general], [slotN], [profile:<name>], [device "<key>"].
 *     Section names are case-sensitive; keys are case-insensitive.
 *   - Entries: key = value (first '=' splits). Empty values are invalid.
 *   - Unknown keys and unknown sections warn (counted in cfg->warnings),
 *     they are not fatal. Invalid values are fatal with file/line context.
 *   - [profile:...] bodies are fully validated (§4.5): control
 *     keys, symbolic evdev names, comma lists, hat polarity, match tokens
 *     and per-axis/per-trigger options.
 */
#include "config/config.h"
#include "physical/mapping.h"
#include "core/util.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

#define SLOT_PREFIX "slot"
#define PROFILE_PREFIX "profile:"
#define DEVICE_PREFIX "device "
#define SEEN_KEYS_MAX 64u
#define LIST_TOKEN_MAX 128u

enum section_kind {
    SEC_NONE = 0,
    SEC_GENERAL,
    SEC_SLOT,
    SEC_PROFILE,
    SEC_DEVICE,
    SEC_UNKNOWN,
};

struct pending_ref {
    char name[VPAD_NAME_MAX];
    uint32_t line;
};

struct pending_dev_slot {
    uint32_t dev_index;
    uint32_t slot;
    uint32_t line;
};

struct parser {
    struct vpad_config *cfg;
    const char *path;
    struct vpad_config_error *err;
    enum section_kind sec;
    uint32_t sec_line;
    uint32_t slot_index;              /* valid when sec == SEC_SLOT */
    uint32_t dev_index;               /* valid when sec == SEC_DEVICE */
    uint32_t profile_index;           /* valid when sec == SEC_PROFILE */
    char seen[SEEN_KEYS_MAX][VPAD_NAME_MAX];
    uint32_t n_seen;
    bool slot_defined[VPAD_MAX_SLOTS + 1];
    uint32_t slot_line[VPAD_MAX_SLOTS + 1];
    struct pending_ref slot_refs[VPAD_MAX_SLOTS];
    uint32_t n_slot_refs;
    struct pending_ref dev_refs[VPAD_MAX_DEVICES];
    struct pending_dev_slot dev_slots[VPAD_MAX_DEVICES];
    uint32_t n_dev_refs;
    uint32_t n_dev_slots;
};

/* --- data-driven key tables (AGENTS.md §13) -------------------------------- */

struct control_name_entry {
    const char *name;
    enum vpad_control_id id;
};

static const struct control_name_entry control_names[] = {
    { "a",          VCTRL_A },
    { "b",          VCTRL_B },
    { "x",          VCTRL_X },
    { "y",          VCTRL_Y },
    { "lb",         VCTRL_LB },
    { "rb",         VCTRL_RB },
    { "back",       VCTRL_BACK },
    { "start",      VCTRL_START },
    { "guide",      VCTRL_GUIDE },
    { "ls",         VCTRL_LS },
    { "rs",         VCTRL_RS },
    { "dpad_up",    VCTRL_DPAD_UP },
    { "dpad_down",  VCTRL_DPAD_DOWN },
    { "dpad_left",  VCTRL_DPAD_LEFT },
    { "dpad_right", VCTRL_DPAD_RIGHT },
    { "left_x",     VCTRL_LEFT_X },
    { "left_y",     VCTRL_LEFT_Y },
    { "right_x",    VCTRL_RIGHT_X },
    { "right_y",    VCTRL_RIGHT_Y },
    { "lt",         VCTRL_LT },
    { "rt",         VCTRL_RT },
    { "lt_button",  VCTRL_LT_BUTTON },
    { "rt_button",  VCTRL_RT_BUTTON },
};

static const char *const axis_names[4] = {
    "left_x", "left_y", "right_x", "right_y",
};
static const char *const trigger_names[2] = { "lt", "rt" };

/* Hat polarity for the dpad_* controls (hat axis unit direction). */
static int hat_natural_polarity(enum vpad_control_id id)
{
    switch (id) {
    case VCTRL_DPAD_UP:    return -1;
    case VCTRL_DPAD_DOWN:  return 1;
    case VCTRL_DPAD_LEFT:  return -1;
    case VCTRL_DPAD_RIGHT: return 1;
    default:               return 0;
    }
}

static bool control_is_hat(enum vpad_control_id id)
{
    return id >= VCTRL_DPAD_UP && id <= VCTRL_DPAD_RIGHT;
}

static bool control_is_stick(enum vpad_control_id id)
{
    return id >= VCTRL_LEFT_X && id <= VCTRL_RIGHT_Y;
}

static bool control_is_trigger(enum vpad_control_id id)
{
    return id == VCTRL_LT || id == VCTRL_RT;
}

static bool control_is_trigger_button(enum vpad_control_id id)
{
    return id == VCTRL_LT_BUTTON || id == VCTRL_RT_BUTTON;
}

static enum vpad_control_id control_lookup(const char *key)
{
    for (size_t i = 0; i < sizeof(control_names) / sizeof(control_names[0]);
         i++) {
        if (strcmp(control_names[i].name, key) == 0) {
            return control_names[i].id;
        }
    }
    return VCTRL_COUNT;                 /* not found */
}

const char *config_bind_policy_name(enum vpad_bind_policy policy)
{
    switch (policy) {
    case VPAD_BIND_FIRST_FREE: return "first-free";
    case VPAD_BIND_STICKY:     return "sticky";
    case VPAD_BIND_FIXED:      return "fixed";
    }
    return "unknown";
}

int config_bind_policy_from_string(const char *text, enum vpad_bind_policy *out)
{
    if (text == NULL || out == NULL) {
        return -1;
    }
    if (util_str_ieq(text, "first-free")) {
        *out = VPAD_BIND_FIRST_FREE;
        return 0;
    }
    if (util_str_ieq(text, "sticky")) {
        *out = VPAD_BIND_STICKY;
        return 0;
    }
    if (util_str_ieq(text, "fixed")) {
        *out = VPAD_BIND_FIXED;
        return 0;
    }
    return -1;
}

const char *config_grab_failure_name(enum vpad_grab_failure policy)
{
    switch (policy) {
    case VPAD_GRAB_FAILED_SKIP:    return "skip";
    case VPAD_GRAB_FAILED_CONTINUE: return "continue";
    }
    return "unknown";
}

int config_grab_failure_from_string(const char *text,
                                    enum vpad_grab_failure *out)
{
    if (text == NULL || out == NULL) {
        return -1;
    }
    if (util_str_ieq(text, "skip")) {
        *out = VPAD_GRAB_FAILED_SKIP;
        return 0;
    }
    if (util_str_ieq(text, "continue")) {
        *out = VPAD_GRAB_FAILED_CONTINUE;
        return 0;
    }
    return -1;
}

const char *config_sink_backend_name(enum vpad_sink_backend backend)
{
    switch (backend) {
    case VPAD_SINK_UINPUT: return "uinput";
    case VPAD_SINK_KERNEL: return "kernel";
    }
    return "unknown";
}

int config_sink_backend_from_string(const char *text,
                                    enum vpad_sink_backend *out)
{
    if (text == NULL || out == NULL) {
        return -1;
    }
    if (util_str_ieq(text, "uinput")) {
        *out = VPAD_SINK_UINPUT;
        return 0;
    }
    if (util_str_ieq(text, "kernel")) {
        *out = VPAD_SINK_KERNEL;
        return 0;
    }
    return -1;
}

/* Default query-socket path (§4.6): $XDG_RUNTIME_DIR/vpad/daemon.sock
 * when XDG_RUNTIME_DIR is set and absolute, /run/vpad/daemon.sock
 * otherwise (the latter needs write permission on /run, typically
 * root-only; the daemon degrades to offline mode with a clear error). */
static void config_default_socket_path(struct vpad_config *cfg)
{
    const char *xrd = getenv("XDG_RUNTIME_DIR");
    if (xrd != NULL && xrd[0] == '/' && xrd[1] != '\0' &&
        strlen(xrd) + strlen("/vpad/daemon.sock") <= VPAD_SOCKET_PATH_MAX) {
        snprintf(cfg->socket_path, sizeof(cfg->socket_path),
                 "%s/vpad/daemon.sock", xrd);
    } else {
        snprintf(cfg->socket_path, sizeof(cfg->socket_path),
                 "/run/vpad/daemon.sock");
    }
    cfg->socket_disabled = false;
}

void config_set_defaults(struct vpad_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->slots = 1u;
    cfg->log_level = VPAD_LOG_INFO;
    cfg->auto_bind = VPAD_BIND_FIRST_FREE;
    cfg->grab_failed = VPAD_GRAB_FAILED_SKIP;
    config_default_socket_path(cfg);
    for (uint32_t i = 0; i < VPAD_MAX_SLOTS; i++) {
        cfg->slot[i].index = i + 1u;
        cfg->slot[i].bind = VPAD_BIND_FIRST_FREE;
        snprintf(cfg->slot[i].profile, sizeof(cfg->slot[i].profile), "auto");
    }
}

/* Copies src into dst with truncation detection. Returns 0, or -ENAMETOOLONG. */
static int copy_path(char *dst, size_t dst_size, const char *src)
{
    int n = snprintf(dst, dst_size, "%s", src);
    if (n < 0 || (size_t)n >= dst_size) {
        return -ENAMETOOLONG;
    }
    return 0;
}

int config_resolve_path(const char *cli_path, char out_path[VPAD_CONFIG_PATH_MAX],
                        bool *out_explicit)
{
    if (cli_path != NULL && cli_path[0] != '\0') {
        *out_explicit = true;
        return copy_path(out_path, VPAD_CONFIG_PATH_MAX, cli_path);
    }

    const char *env = getenv("VPAD_CONFIG");
    if (env != NULL && env[0] != '\0') {
        *out_explicit = true;
        return copy_path(out_path, VPAD_CONFIG_PATH_MAX, env);
    }

    *out_explicit = false;

    char candidate[VPAD_CONFIG_PATH_MAX];

    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg != NULL && xdg[0] == '/') {
        if (snprintf(candidate, sizeof(candidate), "%s/vpad/vpad.ini", xdg)
            < (int)sizeof(candidate)) {
            if (access(candidate, R_OK) == 0) {
                return copy_path(out_path, VPAD_CONFIG_PATH_MAX, candidate);
            }
        }
    } else if (xdg != NULL && xdg[0] != '\0') {
        log_warn("ignoring XDG_CONFIG_HOME='%s': not an absolute path", xdg);
    }

    const char *home = getenv("HOME");
    if (home != NULL && home[0] == '/') {
        if (snprintf(candidate, sizeof(candidate), "%s/.config/vpad/vpad.ini",
                     home) < (int)sizeof(candidate)) {
            if (access(candidate, R_OK) == 0) {
                return copy_path(out_path, VPAD_CONFIG_PATH_MAX, candidate);
            }
        }
    }

    if (access("/etc/vpad/vpad.ini", R_OK) == 0) {
        return copy_path(out_path, VPAD_CONFIG_PATH_MAX, "/etc/vpad/vpad.ini");
    }

    out_path[0] = '\0';
    return -ENOENT;
}

/* --- error / warning reporting ------------------------------------------- */

static void set_error(struct parser *p, uint32_t line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void set_error(struct parser *p, uint32_t line, const char *fmt, ...)
{
    char message[VPAD_ERROR_MSG_MAX];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    if (p->err != NULL) {
        int n = snprintf(p->err->file, sizeof(p->err->file), "%s", p->path);
        if (n < 0 || (size_t)n >= sizeof(p->err->file)) {
            p->err->file[sizeof(p->err->file) - 1u] = '\0';
        }
        p->err->line = line;
        snprintf(p->err->message, sizeof(p->err->message), "%s", message);
    }
    log_error("%s:%u: %s", p->path, line, message);
}

static void warn_at(struct parser *p, uint32_t line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void warn_at(struct parser *p, uint32_t line, const char *fmt, ...)
{
    p->cfg->warnings++;
    va_list args;
    va_start(args, fmt);
    char message[VPAD_ERROR_MSG_MAX];
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    log_warn("%s:%u: %s", p->path, line, message);
}

/* --- validation helpers --------------------------------------------------- */

static bool is_valid_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len >= VPAD_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool profile_is_declared(const struct parser *p, const char *name)
{
    for (uint32_t i = 0; i < p->cfg->n_profiles; i++) {
        if (strcmp(p->cfg->profile[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

int config_find_profile(const struct vpad_config *cfg, const char *name)
{
    if (cfg == NULL || name == NULL) {
        return -1;
    }
    for (uint32_t i = 0; i < cfg->n_profiles; i++) {
        if (strcmp(cfg->profile[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool config_profile_is_known(const struct vpad_config *cfg, const char *name)
{
    if (cfg == NULL || name == NULL) {
        return false;
    }
    if (strcmp(name, "auto") == 0 ||
        strcmp(name, VPAD_PROFILE_BUILTIN_DEFAULT) == 0 ||
        strcmp(name, VPAD_PROFILE_BUILTIN_GENERIC) == 0) {
        return true;
    }
    return config_find_profile(cfg, name) >= 0;
}

static bool seen_key(struct parser *p, const char *key)
{
    for (uint32_t i = 0; i < p->n_seen; i++) {
        if (strcmp(p->seen[i], key) == 0) {
            return true;
        }
    }
    if (p->n_seen < SEEN_KEYS_MAX) {
        snprintf(p->seen[p->n_seen], VPAD_NAME_MAX, "%s", key);
        p->n_seen++;
    }
    return false;
}

static int parse_bind(struct parser *p, const char *value, uint32_t line,
                      enum vpad_bind_policy *out, bool per_slot)
{
    if (config_bind_policy_from_string(value, out) != 0) {
        set_error(p, line,
                  "invalid bind policy '%s': expected first-free, sticky or fixed",
                  value);
        return -EINVAL;
    }
    if (*out != VPAD_BIND_FIRST_FREE && per_slot) {
        warn_at(p, line,
                "per-slot 'bind = %s' is not effective yet: the [general] "
                "auto_bind policy selects slots for all units; this key is "
                "reserved for future per-slot policies",
                value);
    }
    return 0;
}

static int parse_profile_ref(struct parser *p, const char *value, uint32_t line,
                             char *out_name, struct pending_ref *refs,
                             uint32_t *n_refs, uint32_t refs_max)
{
    if (strcmp(value, "auto") != 0 && !is_valid_name(value)) {
        set_error(p, line,
                  "invalid profile name '%s': expected 'auto' or [A-Za-z0-9._-]+",
                  value);
        return -EINVAL;
    }
    if (*n_refs >= refs_max) {
        set_error(p, line, "too many profile references (max %u)", refs_max);
        return -EINVAL;
    }
    snprintf(out_name, VPAD_NAME_MAX, "%s", value);
    snprintf(refs[*n_refs].name, VPAD_NAME_MAX, "%s", value);
    refs[*n_refs].line = line;
    (*n_refs)++;
    return 0;
}

/* --- comma-separated list cursor ------------------------------------------- */

/* Iterates over 'a, b ,c' style lists without modifying the input. The
 * token output is trimmed and NUL-terminated; an empty token is reported
 * as an empty string so callers can reject trailing commas. */
struct list_cursor {
    const char *cursor;
    bool done;
};

static void list_start(struct list_cursor *c, const char *value)
{
    c->cursor = value;
    c->done = false;
}

static const char *list_next(struct list_cursor *c, char *out, size_t out_size)
{
    if (c->done) {
        return NULL;
    }
    const char *comma = strchr(c->cursor, ',');
    size_t len = (comma != NULL) ? (size_t)(comma - c->cursor)
                                 : strlen(c->cursor);
    if (len >= out_size) {
        len = out_size - 1u;
    }
    memcpy(out, c->cursor, len);
    out[len] = '\0';
    char *trimmed = util_trim(out);       /* trims in place */
    if (trimmed != out) {
        memmove(out, trimmed, strlen(trimmed) + 1u);
    }
    if (comma == NULL) {
        c->done = true;
    } else {
        c->cursor = comma + 1;
    }
    return out;
}

/* --- profile body parsing (docs/ARCHITECTURE.md §4.3/§4.5) ----------------- */

static void profile_config_defaults(struct vpad_profile_config *pc)
{
    for (int i = 0; i < 4; i++) {
        pc->axis[i].src_min = -32768;
        pc->axis[i].src_max = 32767;
        pc->axis[i].deadzone = 0;
    }
    for (int i = 0; i < 2; i++) {
        pc->trigger[i].src_min = 0;
        pc->trigger[i].src_max = 255;
        pc->trigger[i].deadzone = 0;
    }
}

/* Parses one "NAME" or "NAME:POL" token and appends it to the control's
 * source list, enforcing the per-control code/polarity rules. */
static int add_control_source(struct parser *p,
                              struct vpad_profile_config *prof,
                              enum vpad_control_id ctrl,
                              const char *token, uint32_t line)
{
    const char *control_name = NULL;
    for (size_t i = 0; i < sizeof(control_names) / sizeof(control_names[0]);
         i++) {
        if (control_names[i].id == ctrl) {
            control_name = control_names[i].name;
            break;
        }
    }

    char name_buf[LIST_TOKEN_MAX];
    const char *colon = strchr(token, ':');
    size_t name_len = (colon != NULL) ? (size_t)(colon - token) : strlen(token);
    if (name_len == 0u || name_len >= sizeof(name_buf)) {
        set_error(p, line,
                  "invalid mapping entry '%s' for control '%s': bad code name",
                  token, control_name);
        return -EINVAL;
    }
    memcpy(name_buf, token, name_len);
    name_buf[name_len] = '\0';
    if (strlen(util_trim(name_buf)) != name_len) {
        set_error(p, line,
                  "invalid mapping entry '%s' for control '%s': space around "
                  "the ':' separator",
                  token, control_name);
        return -EINVAL;
    }

    int8_t polarity = 0;
    if (colon != NULL) {
        char pol_buf[16];
        snprintf(pol_buf, sizeof(pol_buf), "%s", colon + 1);
        char *pol_text = util_trim(pol_buf);
        if (strcmp(pol_text, "-1") == 0) {
            polarity = -1;
        } else if (strcmp(pol_text, "1") == 0) {
            polarity = 1;
        } else {
            set_error(p, line,
                      "invalid polarity '%s' for code '%s' of control '%s': "
                      "expected ':-1' or ':1'",
                      colon + 1, name_buf, control_name);
            return -EINVAL;
        }
    }

    uint8_t ev_type = 0u;
    uint16_t code = 0u;
    if (mapping_lookup_code(name_buf, &ev_type, &code) != 0) {
        set_error(p, line,
                  "unknown evdev code '%s' for control '%s': use a symbolic "
                  "name such as BTN_SOUTH or ABS_X (see vpad.ini.example)",
                  name_buf, control_name);
        return -EINVAL;
    }

    if (control_is_hat(ctrl)) {
        int natural = hat_natural_polarity(ctrl);
        if (ev_type == EV_ABS) {
            if (colon == NULL) {
                set_error(p, line,
                          "control '%s' mapped from axis '%s' needs an "
                          "explicit polarity (for example '%s:%+d')",
                          control_name, name_buf, name_buf, natural);
                return -EINVAL;
            }
            if ((int)polarity != natural) {
                set_error(p, line,
                          "control '%s' from '%s' needs polarity '%+d', "
                          "not '%+d'",
                          control_name, name_buf, natural, (int)polarity);
                return -EINVAL;
            }
        } else {
            if (colon != NULL) {
                set_error(p, line,
                          "polarity is not valid for button code '%s' "
                          "(control '%s')",
                          name_buf, control_name);
                return -EINVAL;
            }
            polarity = (int8_t)natural;
        }
    } else if (control_is_stick(ctrl)) {
        if (colon != NULL) {
            set_error(p, line,
                      "polarity is not valid for stick control '%s'",
                      control_name);
            return -EINVAL;
        }
        if (ev_type != EV_ABS) {
            set_error(p, line,
                      "stick control '%s' needs an axis code (ABS_*), got '%s'",
                      control_name, name_buf);
            return -EINVAL;
        }
    } else if (control_is_trigger_button(ctrl)) {
        if (colon != NULL) {
            set_error(p, line,
                      "polarity is not valid for trigger button control '%s'",
                      control_name);
            return -EINVAL;
        }
        if (ev_type != EV_KEY) {
            set_error(p, line,
                      "digital trigger control '%s' needs a button code "
                      "(BTN_*), got axis code '%s'",
                      control_name, name_buf);
            return -EINVAL;
        }
    } else if (control_is_trigger(ctrl)) {
        if (colon != NULL) {
            set_error(p, line,
                      "polarity is not valid for analog trigger control '%s'",
                      control_name);
            return -EINVAL;
        }
    } else { /* plain buttons a,b,x,y,lb,rb,back,start,guide,ls,rs */
        if (ev_type == EV_ABS) {
            if (colon == NULL) {
                set_error(p, line,
                          "control '%s' mapped from axis '%s' needs an "
                          "explicit polarity (':-1' or ':1')",
                          control_name, name_buf);
                return -EINVAL;
            }
        } else if (colon != NULL) {
            set_error(p, line,
                      "polarity is not valid for button code '%s' "
                      "(control '%s')",
                      name_buf, control_name);
            return -EINVAL;
        }
    }

    if (prof->n_sources[ctrl] >= VPAD_MAX_PROFILE_SOURCES) {
        set_error(p, line,
                  "too many physical codes for control '%s' (max %u)",
                  control_name, VPAD_MAX_PROFILE_SOURCES);
        return -EINVAL;
    }
    struct vpad_map_source *src =
        &prof->sources[ctrl][prof->n_sources[ctrl]++];
    src->ev_type = ev_type;
    src->code = code;
    src->polarity = polarity;
    src->line = line;
    if (prof->ctrl_line[ctrl] == 0u) {
        prof->ctrl_line[ctrl] = line;
    }
    return 0;
}

static int handle_control_key(struct parser *p,
                              struct vpad_profile_config *prof,
                              enum vpad_control_id ctrl,
                              const char *value, uint32_t line)
{
    if (strcmp(value, "none") == 0) {
        if (prof->ctrl_line[ctrl] == 0u) {
            prof->ctrl_line[ctrl] = line;
        }
        return 0;                          /* explicit unmapping: no sources */
    }

    struct list_cursor cur;
    list_start(&cur, value);
    char token[LIST_TOKEN_MAX];
    while (list_next(&cur, token, sizeof(token)) != NULL) {
        if (token[0] == '\0') {
            set_error(p, line,
                      "empty entry in mapping list for value '%s'", value);
            return -EINVAL;
        }
        if (strcmp(token, "none") == 0) {
            set_error(p, line,
                      "'none' cannot be combined with other codes "
                      "(value '%s')", value);
            return -EINVAL;
        }
        int rc = add_control_source(p, prof, ctrl, token, line);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

/* '<stick>_invert | _min | _max | _deadzone' and '<trigger>_min | _max'. */
static int handle_profile_option(struct parser *p,
                                 struct vpad_profile_config *prof,
                                 const char *key, const char *value,
                                 uint32_t line)
{
    const char *option_names[4] = { "invert", "min", "max", "deadzone" };

    for (int axis = 0; axis < 4; axis++) {
        size_t base_len = strlen(axis_names[axis]);
        if (strncmp(key, axis_names[axis], base_len) != 0 ||
            key[base_len] != '_') {
            continue;
        }
        const char *suffix = key + base_len + 1u;
        struct vpad_axis_config *opt = &prof->axis[axis];
        for (int s = 0; s < 4; s++) {
            if (strcmp(suffix, option_names[s]) != 0) {
                continue;
            }
            if (s == 0) {                  /* invert */
                if (util_str_ieq(value, "true") || util_str_ieq(value, "yes") ||
                    util_str_ieq(value, "on") || strcmp(value, "1") == 0) {
                    opt->invert = true;
                    return 0;
                }
                if (util_str_ieq(value, "false") || util_str_ieq(value, "no") ||
                    util_str_ieq(value, "off") || strcmp(value, "0") == 0) {
                    opt->invert = false;
                    return 0;
                }
                set_error(p, line,
                          "invalid boolean '%s' for '%s': expected true or false",
                          value, key);
                return -EINVAL;
            }
            if (s == 3) {                  /* deadzone */
                int32_t dz = 0;
                if (util_parse_i32(value, &dz) != 0 || dz < 0 ||
                    dz > 32767) {
                    set_error(p, line,
                              "invalid value for '%s': '%s' "
                              "(expected integer 0..32767)",
                              key, value);
                        return -EINVAL;
                }
                opt->deadzone = dz;
                return 0;
            }
            int32_t v = 0;
            if (util_parse_i32(value, &v) != 0) {
                set_error(p, line, "invalid integer for '%s': '%s'", key, value);
                return -EINVAL;
            }
            if (s == 1) {                  /* min */
                opt->src_min = v;
                opt->has_min = true;
                opt->min_line = line;
            } else {                       /* max */
                opt->src_max = v;
                opt->has_max = true;
                opt->max_line = line;
            }
            return 0;
        }
        set_error(p, line,
                  "unknown option '%s' for stick '%s' "
                  "(expected %s_invert, %s_min, %s_max or %s_deadzone)",
                  key, axis_names[axis], axis_names[axis], axis_names[axis],
                  axis_names[axis], axis_names[axis]);
        return -EINVAL;
    }

    for (int trig = 0; trig < 2; trig++) {
        size_t base_len = strlen(trigger_names[trig]);
        if (strncmp(key, trigger_names[trig], base_len) != 0 ||
            key[base_len] != '_') {
            continue;
        }
        const char *suffix = key + base_len + 1u;
        if (strcmp(suffix, "min") != 0 && strcmp(suffix, "max") != 0) {
            set_error(p, line,
                      "unknown option '%s' for trigger '%s' "
                      "(expected %s_min or %s_max)",
                      key, trigger_names[trig], trigger_names[trig],
                      trigger_names[trig]);
            return -EINVAL;
        }
        int32_t v = 0;
        if (util_parse_i32(value, &v) != 0) {
            set_error(p, line, "invalid integer for '%s': '%s'", key, value);
            return -EINVAL;
        }
        if (v < 0) {
            set_error(p, line, "invalid value for '%s': '%s' (must be >= 0)",
                      key, value);
            return -EINVAL;
        }
        struct vpad_axis_config *opt = &prof->trigger[trig];
        if (suffix[0] == 'm' && suffix[1] == 'i') {
            opt->src_min = v;
            opt->has_min = true;
            opt->min_line = line;
        } else {
            opt->src_max = v;
            opt->has_max = true;
            opt->max_line = line;
        }
        return 0;
    }
    return 1;                              /* not an option key */
}

static int handle_match_key(struct parser *p, struct vpad_profile_config *prof,
                            const char *value, uint32_t line)
{
    struct list_cursor cur;
    list_start(&cur, value);
    char token[LIST_TOKEN_MAX];
    while (list_next(&cur, token, sizeof(token)) != NULL) {
        if (token[0] == '\0') {
            set_error(p, line, "empty match entry in value '%s'", value);
            return -EINVAL;
        }
        if (prof->n_match >= VPAD_MAX_PROFILE_MATCHES) {
            set_error(p, line, "too many match entries for profile '%s' "
                               "(max %u)", prof->name,
                      VPAD_MAX_PROFILE_MATCHES);
            return -EINVAL;
        }
        struct vpad_identity_ref ref;
        if (identity_parse(token, &ref) != 0) {
            set_error(p, line,
                      "invalid match '%s': expected scheme:pattern with "
                      "scheme uniq, serial, path, vidpid or name "
                      "(for example 'vidpid:045e:028e' or 'name:Xbox *')",
                      token);
            return -EINVAL;
        }
        prof->match[prof->n_match++] = ref;
    }
    return 0;
}

static int handle_profile_key(struct parser *p, const char *key,
                              const char *value, uint32_t line)
{
    struct vpad_profile_config *prof = &p->cfg->profile[p->profile_index];

    if (strcmp(key, "match") == 0) {
        return handle_match_key(p, prof, value, line);
    }

    enum vpad_control_id ctrl = control_lookup(key);
    if (ctrl != VCTRL_COUNT) {
        return handle_control_key(p, prof, ctrl, value, line);
    }

    int rc = handle_profile_option(p, prof, key, value, line);
    if (rc == 1) {
        set_error(p, line,
                  "unknown key '%s' in [profile:%s]: expected a control "
                  "(a, b, x, y, lb, rb, back, start, guide, ls, rs, dpad_*, "
                  "left_x, left_y, right_x, right_y, lt, rt, lt_button, "
                  "rt_button), an axis/trigger option or 'match'",
                  key, prof->name);
        return -EINVAL;
    }
    return rc;
}

/* --- section and key handling --------------------------------------------- */

static int handle_section(struct parser *p, const char *content, uint32_t line)
{
    p->sec = SEC_NONE;
    p->n_seen = 0;

    if (strcmp(content, "general") == 0) {
        p->sec = SEC_GENERAL;
        p->sec_line = line;
        return 0;
    }

    if (strncmp(content, SLOT_PREFIX, strlen(SLOT_PREFIX)) == 0) {
        const char *digits = content + strlen(SLOT_PREFIX);
        uint32_t idx = 0;
        if (util_parse_u32(digits, &idx) != 0 || idx == 0u ||
            idx > VPAD_MAX_SLOTS) {
            set_error(p, line,
                      "invalid section '[%s]': expected [slotN] with 1 <= N <= %u",
                      content, VPAD_MAX_SLOTS);
            return -EINVAL;
        }
        if (p->slot_defined[idx]) {
            set_error(p, line, "duplicate section '[%s]'", content);
            return -EINVAL;
        }
        p->slot_defined[idx] = true;
        p->slot_line[idx] = line;
        p->slot_index = idx;
        p->cfg->slot[idx - 1u].defined = true;
        p->cfg->slot[idx - 1u].bind = p->cfg->auto_bind;
        p->cfg->n_slots_defined++;
        p->sec = SEC_SLOT;
        p->sec_line = line;
        return 0;
    }

    if (strncmp(content, PROFILE_PREFIX, strlen(PROFILE_PREFIX)) == 0) {
        const char *name = content + strlen(PROFILE_PREFIX);
        if (!is_valid_name(name)) {
            set_error(p, line,
                      "invalid profile section '[%s]': name must be [A-Za-z0-9._-]+",
                      content);
            return -EINVAL;
        }
        if (profile_is_declared(p, name)) {
            set_error(p, line, "duplicate profile section '[%s]'", content);
            return -EINVAL;
        }
        if (strcmp(name, VPAD_PROFILE_BUILTIN_DEFAULT) == 0 ||
            strcmp(name, VPAD_PROFILE_BUILTIN_GENERIC) == 0) {
            warn_at(p, line,
                    "profile '%s' shadows the built-in profile of the same "
                    "name", name);
        }
        if (p->cfg->n_profiles >= VPAD_MAX_PROFILES) {
            set_error(p, line, "too many profiles (max %u)", VPAD_MAX_PROFILES);
            return -EINVAL;
        }
        struct vpad_profile_config *pc =
            &p->cfg->profile[p->cfg->n_profiles];
        memset(pc, 0, sizeof(*pc));
        snprintf(pc->name, sizeof(pc->name), "%s", name);
        profile_config_defaults(pc);
        p->profile_index = p->cfg->n_profiles;
        p->cfg->n_profiles++;
        p->sec = SEC_PROFILE;
        p->sec_line = line;
        return 0;
    }

    if (strncmp(content, DEVICE_PREFIX, strlen(DEVICE_PREFIX)) == 0) {
        const char *quoted = content + strlen(DEVICE_PREFIX);
        size_t len = strlen(quoted);
        if (len < 2 || quoted[0] != '"' || quoted[len - 1] != '"') {
            set_error(p, line,
                      "invalid device section '[%s]': expected [device \"<key>\"]",
                      content);
            return -EINVAL;
        }
        char key[VPAD_NAME_MAX];
        snprintf(key, sizeof(key), "%.*s", (int)(len - 2), quoted + 1);
        if (key[0] == '\0') {
            set_error(p, line, "device section '[%s]' has an empty key", content);
            return -EINVAL;
        }
        if (p->cfg->n_devices >= VPAD_MAX_DEVICES) {
            set_error(p, line, "too many device sections (max %u)", VPAD_MAX_DEVICES);
            return -EINVAL;
        }
        for (uint32_t i = 0; i < p->cfg->n_devices; i++) {
            if (strcmp(p->cfg->device[i].key, key) == 0) {
                set_error(p, line, "duplicate device section for key '%s'", key);
                return -EINVAL;
            }
        }
        struct vpad_identity_ref id;
        if (identity_parse(key, &id) != 0) {
            set_error(p, line,
                      "invalid device key '%s': expected scheme:pattern with "
                      "scheme uniq, serial, path, vidpid or name "
                      "(for example 'uniq:aa:bb:cc:dd:ee:ff')", key);
            return -EINVAL;
        }
        struct vpad_device_config *dev = &p->cfg->device[p->cfg->n_devices];
        memset(dev, 0, sizeof(*dev));
        dev->id = id;
        snprintf(dev->key, sizeof(dev->key), "%s", key);
        dev->line = line;
        p->dev_index = p->cfg->n_devices;
        p->cfg->n_devices++;
        p->sec = SEC_DEVICE;
        p->sec_line = line;
        return 0;
    }

    warn_at(p, line, "unknown section '[%s]'; its contents are ignored", content);
    p->sec = SEC_UNKNOWN;
    p->sec_line = line;
    return 0;
}

static int handle_general_key(struct parser *p, const char *key,
                              const char *value, uint32_t line)
{
    if (strcmp(key, "slots") == 0) {
        uint32_t slots = 0;
        if (util_parse_u32(value, &slots) != 0 || slots == 0u ||
            slots > VPAD_MAX_SLOTS) {
            set_error(p, line,
                      "invalid value for 'slots': '%s' (expected integer 1..%u)",
                      value, VPAD_MAX_SLOTS);
            return -EINVAL;
        }
        p->cfg->slots = slots;
        return 0;
    }
    if (strcmp(key, "log_level") == 0) {
        if (log_level_from_string(value, &p->cfg->log_level) != 0) {
            set_error(p, line,
                      "invalid value for 'log_level': '%s' "
                      "(expected error, warn, info, debug or trace)",
                      value);
            return -EINVAL;
        }
        return 0;
    }
    if (strcmp(key, "auto_bind") == 0) {
        return parse_bind(p, value, line, &p->cfg->auto_bind, false);
    }
    if (strcmp(key, "grab_failed") == 0) {
        if (config_grab_failure_from_string(value, &p->cfg->grab_failed) != 0) {
            set_error(p, line,
                      "invalid value for 'grab_failed': '%s' "
                      "(expected skip or continue)",
                      value);
            return -EINVAL;
        }
        return 0;
    }
    if (strcmp(key, "sink") == 0) {
        if (config_sink_backend_from_string(value, &p->cfg->sink) != 0) {
            set_error(p, line,
                      "invalid value for 'sink': '%s' "
                      "(expected uinput or kernel)",
                      value);
            return -EINVAL;
        }
        return 0;
    }
    if (strcmp(key, "sink_path") == 0) {
        if (value[0] != '/') {
            set_error(p, line,
                      "invalid value for 'sink_path': '%s' "
                      "(expected an absolute device node path)",
                      value);
            return -EINVAL;
        }
        if (strlen(value) > VPAD_SOCKET_PATH_MAX) {
            set_error(p, line,
                      "invalid value for 'sink_path': path too long "
                      "(%zu characters, maximum %d)",
                      strlen(value), VPAD_SOCKET_PATH_MAX);
            return -EINVAL;
        }
        snprintf(p->cfg->sink_path, sizeof(p->cfg->sink_path), "%s", value);
        return 0;
    }
    if (strcmp(key, "socket") == 0) {
        if (strcmp(value, "none") == 0) {
            p->cfg->socket_disabled = true;
            p->cfg->socket_path[0] = '\0';
            return 0;
        }
        if (value[0] != '/') {
            set_error(p, line,
                      "invalid value for 'socket': '%s' "
                      "(expected an absolute path or 'none')",
                      value);
            return -EINVAL;
        }
        if (strlen(value) > VPAD_SOCKET_PATH_MAX) {
            set_error(p, line,
                      "invalid value for 'socket': path too long "
                      "(%zu characters, maximum %d; AF_UNIX limit)",
                      strlen(value), VPAD_SOCKET_PATH_MAX);
            return -EINVAL;
        }
        snprintf(p->cfg->socket_path, sizeof(p->cfg->socket_path), "%s", value);
        p->cfg->socket_disabled = false;
        return 0;
    }
    warn_at(p, line, "unknown key '%s' in section '[general]'", key);
    return 0;
}

static int handle_slot_key(struct parser *p, const char *key, const char *value,
                           uint32_t line)
{
    struct vpad_slot_config *slot = &p->cfg->slot[p->slot_index - 1u];
    if (strcmp(key, "bind") == 0) {
        return parse_bind(p, value, line, &slot->bind, true);
    }
    if (strcmp(key, "profile") == 0) {
        return parse_profile_ref(p, value, line, slot->profile,
                                 p->slot_refs, &p->n_slot_refs,
                                 VPAD_MAX_SLOTS);
    }
    warn_at(p, line, "unknown key '%s' in section '[%s%u]'", key, SLOT_PREFIX,
            p->slot_index);
    return 0;
}

static int handle_device_key(struct parser *p, const char *key,
                             const char *value, uint32_t line)
{
    struct vpad_device_config *dev = &p->cfg->device[p->dev_index];
    if (strcmp(key, "slot") == 0) {
        uint32_t slot = 0;
        if (util_parse_u32(value, &slot) != 0 || slot == 0u ||
            slot > VPAD_MAX_SLOTS) {
            set_error(p, line,
                      "invalid value for 'slot': '%s' (expected integer 1..%u)",
                      value, VPAD_MAX_SLOTS);
            return -EINVAL;
        }
        if (p->n_dev_slots >= VPAD_MAX_DEVICES) {
            set_error(p, line, "too many device 'slot' keys (max %u)",
                      VPAD_MAX_DEVICES);
            return -EINVAL;
        }
        p->dev_slots[p->n_dev_slots].dev_index = p->dev_index;
        p->dev_slots[p->n_dev_slots].slot = slot;
        p->dev_slots[p->n_dev_slots].line = line;
        p->n_dev_slots++;
        dev->slot = slot;
        dev->slot_line = line;
        return 0;
    }
    if (strcmp(key, "profile") == 0) {
        int rc = parse_profile_ref(p, value, line, dev->profile, p->dev_refs,
                                   &p->n_dev_refs, VPAD_MAX_DEVICES);
        return rc;
    }
    warn_at(p, line, "unknown key '%s' in device section", key);
    return 0;
}

static int handle_key(struct parser *p, char *key, const char *value,
                      uint32_t line)
{
    util_str_lower(key);

    switch (p->sec) {
    case SEC_GENERAL:
        if (seen_key(p, key)) {
            set_error(p, line, "duplicate key '%s' in section '[general]'", key);
            return -EINVAL;
        }
        return handle_general_key(p, key, value, line);
    case SEC_SLOT:
        if (seen_key(p, key)) {
            set_error(p, line, "duplicate key '%s' in section '[%s%u]'", key,
                      SLOT_PREFIX, p->slot_index);
            return -EINVAL;
        }
        return handle_slot_key(p, key, value, line);
    case SEC_DEVICE:
        if (seen_key(p, key)) {
            set_error(p, line, "duplicate key '%s' in device section", key);
            return -EINVAL;
        }
        return handle_device_key(p, key, value, line);
    case SEC_PROFILE:
        /* `match` may repeat and accumulate; every other key is unique. */
        if (strcmp(key, "match") != 0 && seen_key(p, key)) {
            set_error(p, line, "duplicate key '%s' in [profile:%s]", key,
                      p->cfg->profile[p->profile_index].name);
            return -EINVAL;
        }
        return handle_profile_key(p, key, value, line);
    case SEC_UNKNOWN:
        /* Already warned once at the section header. */
        return 0;
    case SEC_NONE:
    default:
        set_error(p, line, "key '%s' appears before any section header", key);
        return -EINVAL;
    }
}

/* Cross-checks that need the whole file (forward references, ranges). */
static int validate_all(struct parser *p)
{
    for (uint32_t i = 1; i <= VPAD_MAX_SLOTS; i++) {
        if (p->slot_defined[i] && i > p->cfg->slots) {
            set_error(p, p->slot_line[i],
                      "section '[%s%u]' exceeds slots = %u", SLOT_PREFIX, i,
                      p->cfg->slots);
            return -EINVAL;
        }
    }
    for (uint32_t r = 0; r < p->n_slot_refs; r++) {
        if (!config_profile_is_known(p->cfg, p->slot_refs[r].name)) {
            set_error(p, p->slot_refs[r].line,
                      "slot profile '%s' has no matching [profile:%s] section "
                      "(built-in profiles 'default' and 'generic' are always "
                      "available)",
                      p->slot_refs[r].name, p->slot_refs[r].name);
            return -EINVAL;
        }
    }
    for (uint32_t r = 0; r < p->n_dev_refs; r++) {
        if (!config_profile_is_known(p->cfg, p->dev_refs[r].name)) {
            set_error(p, p->dev_refs[r].line,
                      "device profile '%s' has no matching [profile:%s] "
                      "section (built-in profiles 'default' and 'generic' "
                      "are always available)",
                      p->dev_refs[r].name, p->dev_refs[r].name);
            return -EINVAL;
        }
    }
    for (uint32_t d = 0; d < p->n_dev_slots; d++) {
        if (p->dev_slots[d].slot > p->cfg->slots) {
            set_error(p, p->dev_slots[d].line,
                      "device slot %u exceeds slots = %u", p->dev_slots[d].slot,
                      p->cfg->slots);
            return -EINVAL;
        }
    }

    /* Profile bodies: option ranges and duplicate physical codes. */
    for (uint32_t i = 0; i < p->cfg->n_profiles; i++) {
        const struct vpad_profile_config *pc = &p->cfg->profile[i];

        for (int a = 0; a < 4; a++) {
            const struct vpad_axis_config *opt = &pc->axis[a];
            if (opt->src_min >= opt->src_max) {
                uint32_t line = (opt->max_line != 0u) ? opt->max_line
                                                      : opt->min_line;
                set_error(p, (line != 0u) ? line : p->sec_line,
                          "profile '%s': bad range for '%s': min (%d) must be "
                          "less than max (%d)",
                          pc->name, axis_names[a], (int)opt->src_min,
                          (int)opt->src_max);
                return -EINVAL;
            }
        }
        for (int t = 0; t < 2; t++) {
            const struct vpad_axis_config *opt = &pc->trigger[t];
            if (opt->src_min >= opt->src_max) {
                uint32_t line = (opt->max_line != 0u) ? opt->max_line
                                                      : opt->min_line;
                set_error(p, (line != 0u) ? line : p->sec_line,
                          "profile '%s': bad range for '%s': min (%d) must be "
                          "less than max (%d)",
                          pc->name, trigger_names[t], (int)opt->src_min,
                          (int)opt->src_max);
                return -EINVAL;
            }
        }

        for (uint8_t c1 = 0; c1 < VCTRL_COUNT; c1++) {
            for (uint8_t s1 = 0; s1 < pc->n_sources[c1]; s1++) {
                const struct vpad_map_source *a = &pc->sources[c1][s1];
                for (uint8_t c2 = c1; c2 < VCTRL_COUNT; c2++) {
                    uint8_t s2start = (c2 == c1) ? (uint8_t)(s1 + 1u) : 0u;
                    for (uint8_t s2 = s2start; s2 < pc->n_sources[c2]; s2++) {
                        const struct vpad_map_source *b = &pc->sources[c2][s2];
                        if (a->ev_type == b->ev_type && a->code == b->code &&
                            a->polarity == b->polarity) {
                            const char *code_name =
                                mapping_code_name(a->ev_type, a->code);
                            set_error(p, b->line,
                                      "profile '%s': physical code '%s' is "
                                      "mapped twice (controls '%s' at line %u "
                                      "and '%s' at line %u)",
                                      pc->name,
                                      (code_name != NULL) ? code_name : "?",
                                      control_names[c1].name, a->line,
                                      control_names[c2].name, b->line);
                            return -EINVAL;
                        }
                    }
                }
            }
        }
    }
    return 0;
}

/* --- device matching (docs/ARCHITECTURE.md §4.4) ---------------------------- */

static int scheme_rank(enum vpad_id_scheme scheme)
{
    switch (scheme) {
    case VPAD_ID_SCHEME_UNIQ:   return 0;
    case VPAD_ID_SCHEME_SERIAL: return 1;
    case VPAD_ID_SCHEME_PATH:   return 2;
    case VPAD_ID_SCHEME_VIDPID: return 3;
    case VPAD_ID_SCHEME_NAME:   return 4;
    default:                    return 99;
    }
}

const struct vpad_device_config *config_match_device(const struct vpad_config *cfg,
                                                     const struct vpad_device_info *dev)
{
    if (cfg == NULL || dev == NULL) {
        return NULL;
    }
    const struct vpad_device_config *best = NULL;
    int best_rank = 99;
    for (uint32_t i = 0; i < cfg->n_devices; i++) {
        const struct vpad_device_config *d = &cfg->device[i];
        if (!identity_matches(&d->id, dev)) {
            continue;
        }
        int rank = scheme_rank(d->id.scheme);
        if (rank < best_rank) {
            best = d;
            best_rank = rank;
        }
    }
    return best;
}

/* --- file parsing ---------------------------------------------------------- */

int config_load_file(struct vpad_config *cfg, const char *path,
                     bool explicit_source, struct vpad_config_error *err)
{
    if (cfg == NULL || path == NULL || path[0] == '\0') {
        return -EINVAL;
    }
    if (strlen(path) >= VPAD_CONFIG_PATH_MAX) {
        return -ENAMETOOLONG;
    }

    if (err != NULL) {
        memset(err, 0, sizeof(*err));
    }

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        int code = (errno == ENOENT) ? -ENOENT : -EIO;
        if (err != NULL) {
            snprintf(err->file, sizeof(err->file), "%s", path);
            err->line = 0;
            snprintf(err->message, sizeof(err->message),
                     "cannot open config file '%s': %s", path, strerror(errno));
        }
        log_error("cannot open %sconfig file '%s': %s",
                  explicit_source ? "explicitly requested " : "", path,
                  strerror(errno));
        return code;
    }

    struct parser p;
    memset(&p, 0, sizeof(p));
    p.cfg = cfg;
    p.path = path;
    p.err = err;

    char *linebuf = NULL;
    size_t cap = 0;
    uint32_t line_no = 0;
    int rc = 0;

    for (;;) {
        ssize_t n = getline(&linebuf, &cap, f);
        if (n == -1) {
            if (ferror(f)) {
                set_error(&p, line_no, "read error on '%s': %s", path,
                          strerror(errno));
                rc = -EIO;
            }
            break;
        }
        line_no++;
        char *text = util_trim(linebuf);
        if (text[0] == '\0' || text[0] == '#' || text[0] == ';') {
            continue;
        }
        if (text[0] == '[') {
            char *close = strchr(text, ']');
            if (close == NULL || close[1] != '\0') {
                set_error(&p, line_no,
                          "malformed section header '%s': expected '[name]'",
                          text);
                rc = -EINVAL;
                break;
            }
            *close = '\0';
            char *content = util_trim(text + 1);
            rc = handle_section(&p, content, line_no);
            if (rc != 0) {
                break;
            }
            continue;
        }
        char *eq = strchr(text, '=');
        if (eq == NULL) {
            set_error(&p, line_no,
                      "expected 'key = value' or '[section]', got '%s'", text);
            rc = -EINVAL;
            break;
        }
        *eq = '\0';
        char *key = util_trim(text);
        char *value = util_trim(eq + 1);
        if (key[0] == '\0') {
            set_error(&p, line_no, "empty key before '='");
            rc = -EINVAL;
            break;
        }
        if (value[0] == '\0') {
            set_error(&p, line_no, "empty value for key '%s'", key);
            rc = -EINVAL;
            break;
        }
        char key_copy[VPAD_NAME_MAX];
        if (strlen(key) >= VPAD_NAME_MAX) {
            set_error(&p, line_no, "key '%s' is too long (max %u)", key,
                      VPAD_NAME_MAX - 1u);
            rc = -EINVAL;
            break;
        }
        snprintf(key_copy, sizeof(key_copy), "%s", key);
        rc = handle_key(&p, key_copy, value, line_no);
        if (rc != 0) {
            break;
        }
    }

    free(linebuf);
    if (fclose(f) != 0 && rc == 0) {
        set_error(&p, line_no, "failed to close '%s': %s", path, strerror(errno));
        rc = -EIO;
    }
    if (rc != 0) {
        return rc;
    }

    rc = validate_all(&p);
    if (rc != 0) {
        return rc;
    }

    snprintf(cfg->path, sizeof(cfg->path), "%s", path);
    cfg->from_file = true;
    cfg->explicit_source = explicit_source;
    return 0;
}

/* --- reporting -------------------------------------------------------------- */

void config_print(const struct vpad_config *cfg, FILE *out)
{
    if (cfg == NULL || out == NULL) {
        return;
    }
    if (cfg->from_file) {
        fprintf(out, "config file: %s%s\n", cfg->path,
                cfg->explicit_source ? " (explicit)" : "");
    } else {
        fprintf(out, "config file: none (built-in defaults)\n");
    }
    fprintf(out, "slots = %u\n", cfg->slots);
    fprintf(out, "log_level = %s\n", log_level_name(cfg->log_level));
    fprintf(out, "auto_bind = %s\n", config_bind_policy_name(cfg->auto_bind));
    fprintf(out, "grab_failed = %s\n",
            config_grab_failure_name(cfg->grab_failed));
    fprintf(out, "sink = %s\n", config_sink_backend_name(cfg->sink));
    if (cfg->socket_disabled) {
        fprintf(out, "query socket = (disabled)\n");
    } else {
        fprintf(out, "query socket = %s\n", cfg->socket_path);
    }
    for (uint32_t i = 0; i < cfg->slots && i < VPAD_MAX_SLOTS; i++) {
        const struct vpad_slot_config *s = &cfg->slot[i];
        fprintf(out, "slot %u: bind = %s, profile = %s%s\n", s->index,
                config_bind_policy_name(s->bind), s->profile,
                s->defined ? "" : " (default)");
    }
    if (cfg->n_profiles == 0u) {
        fprintf(out, "profiles: none\n");
    } else {
        fprintf(out, "profiles:");
        for (uint32_t i = 0; i < cfg->n_profiles; i++) {
            fprintf(out, " %s", cfg->profile[i].name);
        }
        fputc('\n', out);
    }
    for (uint32_t i = 0; i < cfg->n_profiles; i++) {
        const struct vpad_profile_config *pc = &cfg->profile[i];
        uint32_t mapped = 0u;
        for (uint8_t c = 0; c < VCTRL_COUNT; c++) {
            if (pc->ctrl_line[c] != 0u) {
                mapped++;
            }
        }
        fprintf(out, "profile '%s': match =", pc->name);
        if (pc->n_match == 0u) {
            fprintf(out, " (none)");
        } else {
            for (uint8_t m = 0; m < pc->n_match; m++) {
                fprintf(out, " %s:%s", identity_scheme_name(pc->match[m].scheme),
                        pc->match[m].pattern);
            }
        }
        fprintf(out, "; controls mapped = %u/%d\n", mapped, (int)VCTRL_COUNT);
    }
    fprintf(out, "built-in profiles: %s, %s (declared sections shadow them)\n",
            VPAD_PROFILE_BUILTIN_DEFAULT, VPAD_PROFILE_BUILTIN_GENERIC);
    if (cfg->n_devices == 0u) {
        fprintf(out, "devices: none\n");
    } else {
        fprintf(out, "devices:");
        for (uint32_t i = 0; i < cfg->n_devices; i++) {
            fprintf(out, " \"%s\"", cfg->device[i].key);
        }
        fputc('\n', out);
    }
    for (uint32_t i = 0; i < cfg->n_devices; i++) {
        const struct vpad_device_config *d = &cfg->device[i];
        fprintf(out, "device \"%s\": slot = %u, profile = %s\n", d->key,
                d->slot, (d->profile[0] != '\0') ? d->profile : "(slot default)");
    }
    fprintf(out, "warnings: %u\n", cfg->warnings);
}
