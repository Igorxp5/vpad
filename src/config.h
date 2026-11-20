/* config.h - configuration parsing, validation and path resolution.
 * Public interface only. */
#ifndef VPAD_CONFIG_H
#define VPAD_CONFIG_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "log.h"

#define VPAD_MAX_SLOTS 16u
#define VPAD_NAME_MAX 64u
#define VPAD_MAX_PROFILES 32u
#define VPAD_MAX_DEVICES 16u
#define VPAD_CONFIG_PATH_MAX PATH_MAX
#define VPAD_ERROR_MSG_MAX 256u

/* Binding policy named by `bind =` / `auto_bind =`. Only first-free is
 * implemented (M2+); sticky/fixed are accepted and warn. */
enum vpad_bind_policy {
    VPAD_BIND_FIRST_FREE = 0,
    VPAD_BIND_STICKY,
    VPAD_BIND_FIXED,
};

/* Behavior when EVIOCGRAB fails on a physical source (M2, pinned in
 * docs/ARCHITECTURE.md §8.2). Config key: [general] grab_failed.
 *   skip     - warn and ignore the device (default)
 *   continue - warn and read the device without exclusive access */
enum vpad_grab_failure {
    VPAD_GRAB_FAILED_SKIP = 0,
    VPAD_GRAB_FAILED_CONTINUE,
};

struct vpad_slot_config {
    uint32_t index;                    /* 1-based slot number */
    enum vpad_bind_policy bind;
    char profile[VPAD_NAME_MAX];       /* "auto" or a declared profile name */
    bool defined;                      /* has an explicit [slotN] section */
};

/* Effective configuration. Populated by config_set_defaults() and then,
 * when a file is found, overlaid by config_load_file(). */
struct vpad_config {
    char path[VPAD_CONFIG_PATH_MAX];   /* empty when using built-in defaults */
    bool from_file;
    bool explicit_source;              /* --config or VPAD_CONFIG was used */
    uint32_t slots;                    /* 1..VPAD_MAX_SLOTS, default 1 */
    enum vpad_log_level log_level;
    enum vpad_bind_policy auto_bind;   /* default bind for undefined slots */
    enum vpad_grab_failure grab_failed; /* EVIOCGRAB failure behavior */
    struct vpad_slot_config slot[VPAD_MAX_SLOTS];
    uint32_t n_slots_defined;
    char profiles[VPAD_MAX_PROFILES][VPAD_NAME_MAX];
    uint32_t n_profiles;
    char devices[VPAD_MAX_DEVICES][VPAD_NAME_MAX];
    uint32_t n_devices;
    uint32_t warnings;                 /* non-fatal warnings raised on load */
};

/* Describes the first fatal parse/validation error. line is 1-based, or
 * 0 when the error is not tied to a specific line. */
struct vpad_config_error {
    char file[VPAD_CONFIG_PATH_MAX];
    uint32_t line;
    char message[VPAD_ERROR_MSG_MAX];
};

const char *config_bind_policy_name(enum vpad_bind_policy policy);
int config_bind_policy_from_string(const char *text, enum vpad_bind_policy *out);

/* Name/parse helpers for the grab_failed policy (M2). from_string returns
 * 0 on success, -1 for unknown values. */
const char *config_grab_failure_name(enum vpad_grab_failure policy);
int config_grab_failure_from_string(const char *text,
                                    enum vpad_grab_failure *out);

/* Fills cfg with built-in defaults (slots = 1, log_level = info). */
void config_set_defaults(struct vpad_config *cfg);

/* Resolves the config file path with precedence:
 *   --config > $VPAD_CONFIG > $XDG_CONFIG_HOME/vpad/vpad.ini
 *   > $HOME/.config/vpad/vpad.ini > /etc/vpad/vpad.ini
 * Returns 0 when a path was selected (copied to out_path), -ENOENT when
 * no candidate file exists (out_path is emptied), -ENAMETOOLONG on
 * overflow. Paths from --config / VPAD_CONFIG are returned even when the
 * file does not exist; they are marked explicit and loading them must
 * fail loudly. */
int config_resolve_path(const char *cli_path, char out_path[VPAD_CONFIG_PATH_MAX],
                        bool *out_explicit);

/* Parses one INI file over the (already defaulted) cfg. Returns 0 on
 * success or a negative errno (-ENOENT, -EIO, -EINVAL, -ENAMETOOLONG).
 * On failure err (when non-NULL) receives file/line context. */
int config_load_file(struct vpad_config *cfg, const char *path,
                     bool explicit_source, struct vpad_config_error *err);

/* Prints the effective configuration in a human-readable form. */
void config_print(const struct vpad_config *cfg, FILE *out);

#endif /* VPAD_CONFIG_H */
