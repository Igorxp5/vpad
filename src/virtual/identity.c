/* identity.c - composite physical device identity.
 *
 * Implements the identity grammar of docs/ARCHITECTURE.md §4.4:
 * "scheme:pattern" keys with schemes uniq, serial, path, vidpid and name,
 * case-insensitive glob matching for string schemes, and the canonical
 * composite key with the documented precedence uniq > path > vidpid.
 */
#include "virtual/identity.h"
#include "core/util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

struct scheme_entry {
    const char *name;
    enum vpad_id_scheme scheme;
};

/* Data-driven scheme table (AGENTS.md §13). */
static const struct scheme_entry scheme_table[] = {
    { "uniq",   VPAD_ID_SCHEME_UNIQ },
    { "serial", VPAD_ID_SCHEME_SERIAL },
    { "path",   VPAD_ID_SCHEME_PATH },
    { "vidpid", VPAD_ID_SCHEME_VIDPID },
    { "name",   VPAD_ID_SCHEME_NAME },
};

const char *identity_scheme_name(enum vpad_id_scheme scheme)
{
    for (size_t i = 0; i < sizeof(scheme_table) / sizeof(scheme_table[0]); i++) {
        if (scheme_table[i].scheme == scheme) {
            return scheme_table[i].name;
        }
    }
    return "none";
}

/* Parses exactly `width` hex digits at s; returns the value or -1. */
static int parse_hex_group(const char *s, size_t len, uint16_t *out)
{
    if (len == 0u || len > 4u) {
        return -1;
    }
    uint32_t value = 0u;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        uint32_t digit;
        if (c >= '0' && c <= '9') {
            digit = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (uint32_t)(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = (uint32_t)(c - 'A') + 10u;
        } else {
            return -1;
        }
        value = (value << 4u) | digit;
    }
    *out = (uint16_t)value;
    return 0;
}

int identity_parse(const char *text, struct vpad_identity_ref *out)
{
    if (text == NULL || out == NULL) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));

    const char *colon = strchr(text, ':');
    if (colon == NULL || colon == text) {
        return -EINVAL;
    }
    const char *pattern = colon + 1;

    enum vpad_id_scheme scheme = VPAD_ID_SCHEME_NONE;
    for (size_t i = 0; i < sizeof(scheme_table) / sizeof(scheme_table[0]); i++) {
        size_t name_len = strlen(scheme_table[i].name);
        if ((size_t)(colon - text) == name_len &&
            util_str_ieq_n(text, scheme_table[i].name, name_len)) {
            scheme = scheme_table[i].scheme;
            break;
        }
    }
    if (scheme == VPAD_ID_SCHEME_NONE) {
        return -EINVAL;
    }

    size_t pattern_len = strlen(pattern);
    if (pattern_len == 0u || pattern_len >= VPAD_ID_PATTERN_MAX) {
        return -EINVAL;
    }

    if (scheme == VPAD_ID_SCHEME_VIDPID) {
        const char *mid = strchr(pattern, ':');
        if (mid == NULL) {
            return -EINVAL;
        }
        uint16_t vendor = 0u;
        uint16_t product = 0u;
        if (parse_hex_group(pattern, (size_t)(mid - pattern), &vendor) != 0 ||
            parse_hex_group(mid + 1, strlen(mid + 1), &product) != 0) {
            return -EINVAL;
        }
        out->vendor = vendor;
        out->product = product;
        snprintf(out->pattern, VPAD_ID_PATTERN_MAX, "%04x:%04x",
                 (unsigned)vendor, (unsigned)product);
    } else {
        snprintf(out->pattern, VPAD_ID_PATTERN_MAX, "%s", pattern);
    }
    out->scheme = scheme;
    return 0;
}

bool identity_glob_match(const char *pattern, const char *text)
{
    if (pattern == NULL || text == NULL) {
        return false;
    }
    while (*pattern != '\0') {
        char pc = *pattern;
        if (pc == '*') {
            pattern++;
            /* Try the rest of the pattern at every remaining position. */
            for (;;) {
                if (identity_glob_match(pattern, text)) {
                    return true;
                }
                if (*text == '\0') {
                    return false;
                }
                text++;
            }
        }
        if (*text == '\0') {
            return false;
        }
        if (pc != '?' &&
            tolower((unsigned char)pc) != tolower((unsigned char)*text)) {
            return false;
        }
        pattern++;
        text++;
    }
    return *text == '\0';
}

bool identity_matches(const struct vpad_identity_ref *ref,
                      const struct vpad_device_info *dev)
{
    if (ref == NULL || dev == NULL) {
        return false;
    }
    switch (ref->scheme) {
    case VPAD_ID_SCHEME_UNIQ:
        return dev->uniq != NULL && dev->uniq[0] != '\0' &&
               identity_glob_match(ref->pattern, dev->uniq);
    case VPAD_ID_SCHEME_PATH:
        return dev->phys != NULL && dev->phys[0] != '\0' &&
               identity_glob_match(ref->pattern, dev->phys);
    case VPAD_ID_SCHEME_NAME:
        return dev->name != NULL && dev->name[0] != '\0' &&
               identity_glob_match(ref->pattern, dev->name);
    case VPAD_ID_SCHEME_VIDPID:
        return dev->vendor == ref->vendor && dev->product == ref->product;
    case VPAD_ID_SCHEME_SERIAL:
        /* USB serial strings are udev data, not evdev data: a serial: key
         * can never match on the evdev-only path (docs/RESEARCH.md §6.5). */
        return false;
    case VPAD_ID_SCHEME_NONE:
    default:
        return false;
    }
}

int identity_build_canonical(const struct vpad_device_info *dev,
                             char out_key[VPAD_IDENTITY_KEY_MAX])
{
    if (dev == NULL || out_key == NULL) {
        return -EINVAL;
    }
    if (dev->uniq != NULL && dev->uniq[0] != '\0') {
        int n = snprintf(out_key, VPAD_IDENTITY_KEY_MAX, "uniq:%s", dev->uniq);
        return (n < 0 || (size_t)n >= VPAD_IDENTITY_KEY_MAX) ? -ENAMETOOLONG : 0;
    }
    if (dev->phys != NULL && dev->phys[0] != '\0') {
        int n = snprintf(out_key, VPAD_IDENTITY_KEY_MAX, "path:%s", dev->phys);
        return (n < 0 || (size_t)n >= VPAD_IDENTITY_KEY_MAX) ? -ENAMETOOLONG : 0;
    }
    if (dev->vendor == 0u && dev->product == 0u) {
        /* A 0000:0000 pair carries no identity: reporting it would make
         * unrelated identity-less devices match each other. */
        return -ENODATA;
    }
    int n = snprintf(out_key, VPAD_IDENTITY_KEY_MAX, "vidpid:%04x:%04x",
                     (unsigned)dev->vendor, (unsigned)dev->product);
    return (n < 0 || (size_t)n >= VPAD_IDENTITY_KEY_MAX) ? -ENAMETOOLONG : 0;
}
