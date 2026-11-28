/* config.h - configuration parsing, validation and path resolution.
 * Public interface only. */
#ifndef VPAD_CONFIG_H
#define VPAD_CONFIG_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "virtual/identity.h"
#include "core/log.h"

#define VPAD_MAX_SLOTS 16u
#define VPAD_NAME_MAX 64u
#define VPAD_MAX_PROFILES 32u
#define VPAD_MAX_DEVICES 16u
#define VPAD_CONFIG_PATH_MAX PATH_MAX
#define VPAD_ERROR_MSG_MAX 256u

/* AF_UNIX sun_path holds at most 108 bytes including the NUL, so a
 * socket path may carry at most 107 characters (query socket,
 * docs/ARCHITECTURE.md §4.6). */
#define VPAD_SOCKET_PATH_MAX 107

/* Physical source codes per virtual control in one profile entry list. */
#define VPAD_MAX_PROFILE_SOURCES 8u
/* `match =` tokens per profile. */
#define VPAD_MAX_PROFILE_MATCHES 8u

/* Built-in profile names, always resolvable without a [profile:...]
 * section; a declared section with the same name shadows the built-in
 * (docs/ARCHITECTURE.md §4.5). */
#define VPAD_PROFILE_BUILTIN_DEFAULT "default"
#define VPAD_PROFILE_BUILTIN_GENERIC "generic"

/* Binding policy named by `bind =` / `auto_bind =`. All three are
 * implemented (docs/ARCHITECTURE.md §6). Per-slot `bind =` is parsed but
 * not effective: auto_bind selects the policy for all slots (§6.2). */
enum vpad_bind_policy {
    VPAD_BIND_FIRST_FREE = 0,
    VPAD_BIND_STICKY,
    VPAD_BIND_FIXED,
};

struct vpad_slot_config {
    uint32_t index;                    /* 1-based slot number */
    enum vpad_bind_policy bind;
    char profile[VPAD_NAME_MAX];       /* "auto" or a declared profile name */
    bool defined;                      /* has an explicit [slotN] section */
};

/* Behavior when EVIOCGRAB fails on a physical source (pinned in
 * docs/ARCHITECTURE.md §8.2). Config key: [general] grab_failed.
 *   skip     - warn and ignore the device (default)
 *   continue - warn and read the device without exclusive access */
enum vpad_grab_failure {
    VPAD_GRAB_FAILED_SKIP = 0,
    VPAD_GRAB_FAILED_CONTINUE,
};

/* Output sink backend named by `sink =` (docs/ARCHITECTURE.md §5.6).
 *   uinput - /dev/uinput, the default (pads live and die with the daemon)
 *   kernel - the optional vpad_ctl module: pads are owned by the kernel
 *            and survive daemon restarts. The daemon falls back to
 *            uinput with a logged error when the module is unavailable.
 * Config keys: [general] sink, sink_path. */
enum vpad_sink_backend {
    VPAD_SINK_UINPUT = 0,
    VPAD_SINK_KERNEL,
};

/* Name/parse helpers for the sink backend. from_string returns 0 on
 * success, -1 for unknown values. */
const char *config_sink_backend_name(enum vpad_sink_backend backend);
int config_sink_backend_from_string(const char *text,
                                    enum vpad_sink_backend *out);

/* Virtual controls addressable in [profile:...] sections. The lower
 * case key spellings are a,b,x,y,lb,rb,back,start,guide,ls,rs,
 * dpad_up,dpad_down,dpad_left,dpad_right,left_x,left_y,right_x,right_y,
 * lt,rt,lt_button,rt_button. */
enum vpad_control_id {
    VCTRL_A = 0,
    VCTRL_B,
    VCTRL_X,
    VCTRL_Y,
    VCTRL_LB,
    VCTRL_RB,
    VCTRL_BACK,
    VCTRL_START,
    VCTRL_GUIDE,
    VCTRL_LS,
    VCTRL_RS,
    VCTRL_DPAD_UP,
    VCTRL_DPAD_DOWN,
    VCTRL_DPAD_LEFT,
    VCTRL_DPAD_RIGHT,
    VCTRL_LEFT_X,
    VCTRL_LEFT_Y,
    VCTRL_RIGHT_X,
    VCTRL_RIGHT_Y,
    VCTRL_LT,
    VCTRL_RT,
    VCTRL_LT_BUTTON,
    VCTRL_RT_BUTTON,
    VCTRL_COUNT
};

/* One resolved physical source of a virtual control. (ev_type, code) uses
 * evdev code spaces (EV_KEY / EV_ABS from linux/input.h); the symbolic
 * name is resolved at config parse time so the event hot path sees only
 * numbers. */
struct vpad_map_source {
    uint8_t ev_type;
    uint16_t code;
    int8_t polarity;                  /* 0 = none/raw; -1 or +1 = hat polarity */
    uint32_t line;                    /* defining line, for diagnostics */
};

/* Per-axis / per-trigger scaling options (docs/ARCHITECTURE.md §4.3).
 * Sticks use all fields; analog triggers use src_min/src_max only. */
struct vpad_axis_config {
    bool invert;
    int32_t src_min;                  /* physical input range */
    int32_t src_max;
    int32_t deadzone;                 /* normalized units, 0 = off */
    bool has_min;
    bool has_max;
    uint32_t min_line;
    uint32_t max_line;
};

/* A parsed [profile:<name>] section. Fully validated at parse time:
 * control keys, symbolic evdev codes, polarity tokens, match tokens and
 * option ranges all carry file/line diagnostics. */
struct vpad_profile_config {
    char name[VPAD_NAME_MAX];
    struct vpad_identity_ref match[VPAD_MAX_PROFILE_MATCHES];
    uint8_t n_match;
    struct vpad_map_source sources[VCTRL_COUNT][VPAD_MAX_PROFILE_SOURCES];
    uint8_t n_sources[VCTRL_COUNT];
    uint32_t ctrl_line[VCTRL_COUNT];  /* first line defining each control */
    struct vpad_axis_config axis[4];  /* left_x, left_y, right_x, right_y */
    struct vpad_axis_config trigger[2]; /* lt, rt (src_min/src_max only) */
};

/* A parsed [device "<key>"] section. The profile key overrides the
 * slot profile for the matching unit; the slot key pins the unit to a
 * slot under every bind policy (docs/ARCHITECTURE.md §6.2). */
struct vpad_device_config {
    struct vpad_identity_ref id;      /* parsed composite key */
    char key[VPAD_NAME_MAX];          /* key as written in the file */
    char profile[VPAD_NAME_MAX];      /* empty when no profile override */
    uint32_t slot;                    /* 0 when unset */
    uint32_t slot_line;
    uint32_t line;                    /* section header line */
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
    /* Output sink backend (§5.6). sink_path is the control-node override
     * (empty = backend default: /dev/uinput or /dev/vpad-ctl). */
    enum vpad_sink_backend sink;
    char sink_path[VPAD_SOCKET_PATH_MAX + 1];
    /* Daemon query socket (docs/ARCHITECTURE.md §4.6). Default:
     * $XDG_RUNTIME_DIR/vpad/daemon.sock when XDG_RUNTIME_DIR is an
     * absolute path, /run/vpad/daemon.sock otherwise. `socket = none`
     * disables the listener entirely. */
    char socket_path[VPAD_SOCKET_PATH_MAX + 1];
    bool socket_disabled;
    struct vpad_slot_config slot[VPAD_MAX_SLOTS];
    uint32_t n_slots_defined;
    struct vpad_profile_config profile[VPAD_MAX_PROFILES];
    uint32_t n_profiles;
    struct vpad_device_config device[VPAD_MAX_DEVICES];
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

/* Name/parse helpers for the grab_failed policy. from_string returns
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

/* Index of the declared profile with this name, or -1. Names equal to the
 * built-ins without a declared section are NOT reported here; use
 * config_profile_is_known for reference validation. */
int config_find_profile(const struct vpad_config *cfg, const char *name);

/* True when name is "auto", a declared profile or a built-in profile
 * name (default, generic). */
bool config_profile_is_known(const struct vpad_config *cfg, const char *name);

/* Best-matching [device] section for a live device, using the §4.4
 * identity precedence uniq > serial > path > vidpid > name; ties within
 * one scheme resolve to the first declared section. NULL when none
 * matches. */
const struct vpad_device_config *config_match_device(const struct vpad_config *cfg,
                                                     const struct vpad_device_info *dev);

/* Prints the effective configuration in a human-readable form. */
void config_print(const struct vpad_config *cfg, FILE *out);

#endif /* VPAD_CONFIG_H */
