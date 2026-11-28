/* edit.c - INI text editing for the attach/map CLI (docs/ARCHITECTURE.md
 * §4.7).
 *
 * The editor keeps the file's own text (comments, spacing, unrelated
 * sections) and changes exactly one section:
 *
 *   - a missing section is appended at the end, preceded by a blank line;
 *   - an existing `[device "<key>"]` section keeps its keys except
 *     `profile =`, which is replaced in place (or inserted after the
 *     header when absent);
 *   - an existing `[profile:<name>]` section keeps its header and gets
 *     the new body when replace = true;
 *   - replace = false never rewrites an existing section
 *     (CONFIG_EDIT_UNCHANGED), which is how callers detect that an
 *     overwrite needs confirmation.
 *
 * Output is normalized to end with exactly one newline. */
#include "config/edit.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "config/config.h"
#include "core/util.h"
#include "virtual/identity.h"

#define EDIT_LINES_MAX 512u
#define DEVICE_PREFIX "device "
#define PROFILE_PREFIX "profile:"

struct edit_lines {
    const char *ptr[EDIT_LINES_MAX];
    size_t len[EDIT_LINES_MAX];
    size_t n;
};

struct edit_out {
    char *dst;
    size_t size;
    size_t used;
    bool overflow;
};

static void out_str(struct edit_out *o, const char *s)
{
    size_t n = strlen(s);
    if (o->used + n + 1u > o->size) {
        o->overflow = true;
        return;
    }
    memcpy(o->dst + o->used, s, n);
    o->used += n;
    o->dst[o->used] = '\0';
}

static void out_line(struct edit_out *o, const struct edit_lines *l, size_t i)
{
    if (o->used + l->len[i] + 2u > o->size) {
        o->overflow = true;
        return;
    }
    memcpy(o->dst + o->used, l->ptr[i], l->len[i]);
    o->used += l->len[i];
    o->dst[o->used++] = '\n';
    o->dst[o->used] = '\0';
}

static int split_lines(const char *content, struct edit_lines *l)
{
    l->n = 0u;
    if (content == NULL || content[0] == '\0') {
        return 0;
    }
    const char *p = content;
    while (*p != '\0') {
        if (l->n >= EDIT_LINES_MAX) {
            return -EFBIG;
        }
        const char *nl = strchr(p, '\n');
        size_t len = (nl != NULL) ? (size_t)(nl - p) : strlen(p);
        l->ptr[l->n] = p;
        l->len[l->n] = len;
        l->n++;
        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }
    return 0;
}

static void trim(const char *ptr, size_t len, const char **start, size_t *out_len)
{
    const char *s = ptr;
    size_t n = len;
    while (n > 0u && (s[0] == ' ' || s[0] == '\t' || s[0] == '\r')) {
        s++;
        n--;
    }
    while (n > 0u && (s[n - 1u] == ' ' || s[n - 1u] == '\t' ||
                      s[n - 1u] == '\r')) {
        n--;
    }
    *start = s;
    *out_len = n;
}

static bool line_is_blank(const char *ptr, size_t len)
{
    const char *s;
    size_t n;
    trim(ptr, len, &s, &n);
    return n == 0u || s[0] == '#' || s[0] == ';';
}

/* Extract the trimmed inside of a `[...]` header line, or NULL. */
static const char *header_inner(const char *ptr, size_t len, size_t *out_len)
{
    const char *s;
    size_t n;
    trim(ptr, len, &s, &n);
    if (n < 2u || s[0] != '[' || s[n - 1u] != ']') {
        return NULL;
    }
    *out_len = n - 2u;
    return s + 1u;
}

static bool header_is_device_key(const char *ptr, size_t len, const char *key)
{
    size_t inner_len = 0u;
    const char *inner = header_inner(ptr, len, &inner_len);
    if (inner == NULL) {
        return false;
    }
    if (inner_len <= strlen(DEVICE_PREFIX) ||
        strncmp(inner, DEVICE_PREFIX, strlen(DEVICE_PREFIX)) != 0) {
        return false;
    }
    const char *quoted = inner + strlen(DEVICE_PREFIX);
    size_t qlen = inner_len - strlen(DEVICE_PREFIX);
    if (qlen < 2u || quoted[0] != '"' || quoted[qlen - 1u] != '"') {
        return false;
    }
    qlen -= 2u;
    return strlen(key) == qlen && strncmp(quoted + 1u, key, qlen) == 0;
}

static bool header_is_profile_name(const char *ptr, size_t len,
                                   const char *name)
{
    size_t inner_len = 0u;
    const char *inner = header_inner(ptr, len, &inner_len);
    if (inner == NULL) {
        return false;
    }
    if (inner_len <= strlen(PROFILE_PREFIX) ||
        strncmp(inner, PROFILE_PREFIX, strlen(PROFILE_PREFIX)) != 0) {
        return false;
    }
    const char *got = inner + strlen(PROFILE_PREFIX);
    size_t glen = inner_len - strlen(PROFILE_PREFIX);
    return strlen(name) == glen && strncmp(got, name, glen) == 0;
}

static size_t find_section(const struct edit_lines *l, bool device,
                           const char *identity)
{
    for (size_t i = 0; i < l->n; i++) {
        if (device && header_is_device_key(l->ptr[i], l->len[i], identity)) {
            return i;
        }
        if (!device && header_is_profile_name(l->ptr[i], l->len[i], identity)) {
            return i;
        }
    }
    return (size_t)-1;
}

static size_t find_next_header(const struct edit_lines *l, size_t from)
{
    for (size_t i = from; i < l->n; i++) {
        size_t inner_len = 0u;
        if (header_inner(l->ptr[i], l->len[i], &inner_len) != NULL) {
            return i;
        }
    }
    return l->n;
}

/* True when the line is a `profile = ...` key line (keys are
 * case-insensitive per docs/ARCHITECTURE.md §4.2). */
static bool line_is_profile_key(const char *ptr, size_t len)
{
    const char *eq = memchr(ptr, '=', len);
    if (eq == NULL) {
        return false;
    }
    const char *s;
    size_t n;
    trim(ptr, (size_t)(eq - ptr), &s, &n);
    return n == 7u && util_str_ieq_n(s, "profile", n);
}

static bool name_is_valid(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    for (const char *p = name; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool device_key_is_representable(const char *key)
{
    if (key == NULL || key[0] == '\0' ||
        strlen(key) >= VPAD_NAME_MAX) {
        return false;
    }
    if (strchr(key, '"') != NULL || strchr(key, '\n') != NULL) {
        return false;
    }
    struct vpad_identity_ref ref;
    return identity_parse(key, &ref) == 0;
}

static void copy_all(struct edit_out *o, const struct edit_lines *l,
                     size_t from, size_t to)
{
    for (size_t i = from; i < to && i < l->n; i++) {
        out_line(o, l, i);
    }
}

/* Copy all lines, then a blank-line separator when text remains. */
static void copy_all_with_gap(struct edit_out *o, const struct edit_lines *l)
{
    copy_all(o, l, 0u, l->n);
    if (l->n > 0u && !line_is_blank(l->ptr[l->n - 1u], l->len[l->n - 1u])) {
        out_str(o, "\n");
    }
}

/* --- config_edit_device ---------------------------------------------------- */

int config_edit_device(char *dst, size_t dst_size, const char *content,
                       const char *key, const char *profile, bool replace,
                       bool *out_had_section)
{
    if (dst == NULL || dst_size == 0u || key == NULL || profile == NULL) {
        return -EINVAL;
    }
    if (!device_key_is_representable(key)) {
        return -EINVAL;
    }
    if (!name_is_valid(profile)) {
        return -EINVAL;
    }
    if (content != NULL && strlen(content) > VPAD_EDIT_CONTENT_MAX) {
        return -EFBIG;
    }

    struct edit_lines l;
    int rc = split_lines(content, &l);
    if (rc != 0) {
        return rc;
    }

    char header[VPAD_NAME_MAX + 32u];
    char keyline[VPAD_NAME_MAX + 32u];
    snprintf(header, sizeof(header), "[device \"%s\"]", key);
    snprintf(keyline, sizeof(keyline), "profile = %s", profile);

    struct edit_out o = { .dst = dst, .size = dst_size, .used = 0u,
                          .overflow = false };
    dst[0] = '\0';

    size_t h = find_section(&l, true, key);
    if (out_had_section != NULL) {
        *out_had_section = (h != (size_t)-1);
    }
    if (h == (size_t)-1) {
        copy_all_with_gap(&o, &l);
        out_str(&o, header);
        out_str(&o, "\n");
        out_str(&o, keyline);
        out_str(&o, "\n");
        if (o.overflow) {
            return -ERANGE;
        }
        return CONFIG_EDIT_APPENDED;
    }

    if (!replace) {
        copy_all(&o, &l, 0u, l.n);
        if (o.overflow) {
            return -ERANGE;
        }
        return CONFIG_EDIT_UNCHANGED;
    }

    size_t end = find_next_header(&l, h + 1u);
    copy_all(&o, &l, 0u, h);
    out_str(&o, header);
    out_str(&o, "\n");
    out_str(&o, keyline);
    out_str(&o, "\n");
    for (size_t i = h + 1u; i < end; i++) {
        if (!line_is_profile_key(l.ptr[i], l.len[i])) {
            out_line(&o, &l, i);
        }
    }
    copy_all(&o, &l, end, l.n);
    if (o.overflow) {
        return -ERANGE;
    }
    return CONFIG_EDIT_UPDATED;
}

/* --- config_edit_profile --------------------------------------------------- */

int config_edit_profile(char *dst, size_t dst_size, const char *content,
                        const char *name, const char *const *lines,
                        size_t n_lines, bool replace, bool *out_had_section)
{
    if (dst == NULL || dst_size == 0u || name == NULL) {
        return -EINVAL;
    }
    if (n_lines > 0u && lines == NULL) {
        return -EINVAL;
    }
    if (!name_is_valid(name)) {
        return -EINVAL;
    }
    for (size_t i = 0u; i < n_lines; i++) {
        if (lines[i] == NULL || lines[i][0] == '\0' ||
            strchr(lines[i], '\n') != NULL) {
            return -EINVAL;
        }
    }
    if (content != NULL && strlen(content) > VPAD_EDIT_CONTENT_MAX) {
        return -EFBIG;
    }

    struct edit_lines l;
    int rc = split_lines(content, &l);
    if (rc != 0) {
        return rc;
    }

    char header[VPAD_NAME_MAX + 32u];
    snprintf(header, sizeof(header), "[profile:%s]", name);

    struct edit_out o = { .dst = dst, .size = dst_size, .used = 0u,
                          .overflow = false };
    dst[0] = '\0';

    size_t h = find_section(&l, false, name);
    if (out_had_section != NULL) {
        *out_had_section = (h != (size_t)-1);
    }
    if (h == (size_t)-1) {
        copy_all_with_gap(&o, &l);
        out_str(&o, header);
        out_str(&o, "\n");
        for (size_t i = 0u; i < n_lines; i++) {
            out_str(&o, lines[i]);
            out_str(&o, "\n");
        }
        if (o.overflow) {
            return -ERANGE;
        }
        return CONFIG_EDIT_APPENDED;
    }

    if (!replace) {
        copy_all(&o, &l, 0u, l.n);
        if (o.overflow) {
            return -ERANGE;
        }
        return CONFIG_EDIT_UNCHANGED;
    }

    size_t end = find_next_header(&l, h + 1u);
    copy_all(&o, &l, 0u, h);
    out_str(&o, header);
    out_str(&o, "\n");
    for (size_t i = 0u; i < n_lines; i++) {
        out_str(&o, lines[i]);
        out_str(&o, "\n");
    }
    copy_all(&o, &l, end, l.n);
    if (o.overflow) {
        return -ERANGE;
    }
    return CONFIG_EDIT_UPDATED;
}
