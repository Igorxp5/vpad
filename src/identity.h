/* identity.h - composite physical device identity. Public interface only.
 * Implemented in M3: scheme parsing, identity matching and canonical key
 * building (docs/ARCHITECTURE.md §4.4). */
#ifndef VPAD_IDENTITY_H
#define VPAD_IDENTITY_H

#include <stdbool.h>
#include <stdint.h>

#define VPAD_IDENTITY_KEY_MAX 128
#define VPAD_ID_PATTERN_MAX 128

/* Identity key schemes. A key is written "scheme:pattern", for example
 * "uniq:aa:bb:cc:dd:ee:ff" or "vidpid:045e:028e". Serial numbers are only
 * visible through udev, not plain evdev ioctls; a serial: key therefore
 * never matches on the evdev-only path (docs/RESEARCH.md §6.5). */
enum vpad_id_scheme {
    VPAD_ID_SCHEME_NONE = 0,
    VPAD_ID_SCHEME_UNIQ,      /* Bluetooth MAC / driver uniq string (EVIOCGUNIQ) */
    VPAD_ID_SCHEME_SERIAL,    /* USB serial string (udev only) */
    VPAD_ID_SCHEME_PATH,      /* physical port path (EVIOCGPHYS) */
    VPAD_ID_SCHEME_VIDPID,    /* vendor:product pair (EVIOCGID) */
    VPAD_ID_SCHEME_NAME,      /* device name pattern (EVIOCGNAME) */
};

/* A parsed identity key ("scheme:pattern"). For vidpid: the pattern is the
 * normalized "vvvv:pppp" string and vendor/product are also filled. */
struct vpad_identity_ref {
    enum vpad_id_scheme scheme;
    char pattern[VPAD_ID_PATTERN_MAX];
    uint16_t vendor;
    uint16_t product;
};

/* What v-pad knows about a live device from an evdev probe. String fields
 * may be NULL or empty when the identity source is absent. */
struct vpad_device_info {
    const char *name;
    const char *phys;
    const char *uniq;
    uint16_t bustype;
    uint16_t vendor;
    uint16_t product;
};

/* Human-readable scheme name ("uniq", "serial", ...); never NULL. */
const char *identity_scheme_name(enum vpad_id_scheme scheme);

/* Parses "scheme:pattern". Schemes are matched case-insensitively; the
 * pattern is kept verbatim. vidpid: requires exactly "vvvv:pppp" (1-4 hex
 * digits each) and normalizes the pattern to lowercase 4+4 digits.
 * Returns 0 or -EINVAL (unknown scheme, empty pattern, bad vidpid,
 * overlong pattern). */
int identity_parse(const char *text, struct vpad_identity_ref *out);

/* Case-insensitive glob match: '*' matches any run of characters, '?'
 * matches exactly one. No escapes, no character classes. Deterministic,
 * heap-free. */
bool identity_glob_match(const char *pattern, const char *text);

/* True when ref matches the live device:
 *   uniq/path/name: case-insensitive glob of the pattern against the
 *                   corresponding evdev string (absent string never matches);
 *   vidpid:         exact vendor/product equality;
 *   serial:         never matches on the evdev-only path (no udev data). */
bool identity_matches(const struct vpad_identity_ref *ref,
                      const struct vpad_device_info *dev);

/* Builds the canonical composite key for a live device using the §4.4
 * precedence: uniq > path (phys) > vidpid. Copies "scheme:pattern" into
 * out_key. Returns 0, -EINVAL for invalid arguments or -ENODATA when no
 * identity source is available at all. */
int identity_build_canonical(const struct vpad_device_info *dev,
                             char out_key[VPAD_IDENTITY_KEY_MAX]);

#endif /* VPAD_IDENTITY_H */
