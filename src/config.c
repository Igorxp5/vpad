/* config.c - INI parser, validation and path resolution.
 *
 * Grammar (see docs/ARCHITECTURE.md §4):
 *   - Comments start with '#' or ';'; blank lines are ignored.
 *   - Sections: [general], [slotN], [profile:<name>], [device "<key>"].
 *     Section names are case-sensitive; keys are case-insensitive.
 *   - Entries: key = value (first '=' splits). Empty values are invalid.
 *   - Unknown keys and unknown sections warn (counted in cfg->warnings),
 *     they are not fatal. Invalid values are fatal with file/line context.
 */
#include "config.h"

#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SLOT_PREFIX "slot"
#define PROFILE_PREFIX "profile:"
#define DEVICE_PREFIX "device "
#define SEEN_KEYS_MAX 32u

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
        if (strcmp(p->cfg->profiles[i], name) == 0) {
            return true;
        }
    }
    return false;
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
                      enum vpad_bind_policy *out)
{
    if (config_bind_policy_from_string(value, out) != 0) {
        set_error(p, line,
                  "invalid bind policy '%s': expected first-free, sticky or fixed",
                  value);
        return -EINVAL;
    }
    if (*out != VPAD_BIND_FIRST_FREE) {
        warn_at(p, line,
                "bind policy '%s' is not implemented yet (planned for M5); "
                "it will fall back to first-free at runtime",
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
        if (p->cfg->n_profiles >= VPAD_MAX_PROFILES) {
            set_error(p, line, "too many profiles (max %u)", VPAD_MAX_PROFILES);
            return -EINVAL;
        }
        snprintf(p->cfg->profiles[p->cfg->n_profiles], VPAD_NAME_MAX, "%s", name);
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
            if (strcmp(p->cfg->devices[i], key) == 0) {
                set_error(p, line, "duplicate device section for key '%s'", key);
                return -EINVAL;
            }
        }
        snprintf(p->cfg->devices[p->cfg->n_devices], VPAD_NAME_MAX, "%s", key);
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
        return parse_bind(p, value, line, &p->cfg->auto_bind);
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
    warn_at(p, line, "unknown key '%s' in section '[general]'", key);
    return 0;
}

static int handle_slot_key(struct parser *p, const char *key, const char *value,
                           uint32_t line)
{
    struct vpad_slot_config *slot = &p->cfg->slot[p->slot_index - 1u];
    if (strcmp(key, "bind") == 0) {
        return parse_bind(p, value, line, &slot->bind);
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
        return 0;
    }
    if (strcmp(key, "profile") == 0) {
        char scratch[VPAD_NAME_MAX];
        return parse_profile_ref(p, value, line, scratch, p->dev_refs,
                                 &p->n_dev_refs, VPAD_MAX_DEVICES);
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
        /* Profile bodies are validated by the mapping module (M3). M0
         * accepts any syntactically valid key = value here. */
        return 0;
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
        if (strcmp(p->slot_refs[r].name, "auto") == 0) {
            continue;
        }
        if (!profile_is_declared(p, p->slot_refs[r].name)) {
            set_error(p, p->slot_refs[r].line,
                      "slot profile '%s' has no matching [profile:%s] section",
                      p->slot_refs[r].name, p->slot_refs[r].name);
            return -EINVAL;
        }
    }
    for (uint32_t r = 0; r < p->n_dev_refs; r++) {
        if (strcmp(p->dev_refs[r].name, "auto") == 0) {
            continue;
        }
        if (!profile_is_declared(p, p->dev_refs[r].name)) {
            set_error(p, p->dev_refs[r].line,
                      "device profile '%s' has no matching [profile:%s] section",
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
    return 0;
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
            fprintf(out, " %s", cfg->profiles[i]);
        }
        fputc('\n', out);
    }
    if (cfg->n_devices == 0u) {
        fprintf(out, "devices: none\n");
    } else {
        fprintf(out, "devices:");
        for (uint32_t i = 0; i < cfg->n_devices; i++) {
            fprintf(out, " \"%s\"", cfg->devices[i]);
        }
        fputc('\n', out);
    }
    fprintf(out, "warnings: %u\n", cfg->warnings);
}
