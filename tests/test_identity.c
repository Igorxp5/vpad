/* test_identity.c - identity module: key grammar parsing, glob
 * matching, per-scheme matching against a live device, and canonical key
 * precedence. Pure and deterministic. */
#include "virtual/identity.h"
#include "test.h"

#include <errno.h>
#include <string.h>

/* --- identity_parse ---------------------------------------------------------- */

static int test_parse_schemes(void)
{
    struct vpad_identity_ref ref;

    EXPECT_EQ_INT(identity_parse("uniq:aa:bb:cc:dd:ee:ff", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_UNIQ);
    EXPECT(strcmp(ref.pattern, "aa:bb:cc:dd:ee:ff") == 0);

    EXPECT_EQ_INT(identity_parse("path:usb-0:1.14:1.0/input/event5", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_PATH);

    EXPECT_EQ_INT(identity_parse("name:Xbox 360 Gamepad", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_NAME);
    EXPECT(strcmp(ref.pattern, "Xbox 360 Gamepad") == 0);  /* verbatim */

    EXPECT_EQ_INT(identity_parse("serial:12345", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_SERIAL);

    /* scheme is case-insensitive */
    EXPECT_EQ_INT(identity_parse("UNIQ:aa:bb", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_UNIQ);
    return 0;
}

static int test_parse_vidpid(void)
{
    struct vpad_identity_ref ref;

    EXPECT_EQ_INT(identity_parse("vidpid:045e:028e", &ref), 0);
    EXPECT_EQ_INT(ref.scheme, VPAD_ID_SCHEME_VIDPID);
    EXPECT_EQ_INT(ref.vendor, 0x045eu);
    EXPECT_EQ_INT(ref.product, 0x028eu);
    EXPECT(strcmp(ref.pattern, "045e:028e") == 0);

    /* uppercase and short hex forms normalize to lowercase 4+4 digits */
    EXPECT_EQ_INT(identity_parse("vidpid:45E:28E", &ref), 0);
    EXPECT(strcmp(ref.pattern, "045e:028e") == 0);
    EXPECT_EQ_INT(ref.vendor, 0x045eu);

    /* errors: missing parts, non-hex, too many digits */
    EXPECT_EQ_INT(identity_parse("vidpid:045e", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("vidpid:045e:", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("vidpid:zzzz:028e", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("vidpid:12345:028e", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("vidpid:045e:028e:9", &ref), -EINVAL);
    return 0;
}

static int test_parse_errors(void)
{
    struct vpad_identity_ref ref;

    EXPECT_EQ_INT(identity_parse(NULL, &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("uniq:aa", NULL), -EINVAL);
    EXPECT_EQ_INT(identity_parse("", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("no colon here", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("bogus:scheme", &ref), -EINVAL);
    EXPECT_EQ_INT(identity_parse("uniq:", &ref), -EINVAL);       /* empty pattern */
    EXPECT_EQ_INT(identity_parse(":", &ref), -EINVAL);

    char huge[VPAD_ID_PATTERN_MAX + 64];
    memset(huge, 'a', sizeof(huge) - 1u);
    huge[sizeof(huge) - 1u] = '\0';
    char key[sizeof(huge) + 8];
    memcpy(key, "name:", 5u);
    memcpy(key + 5u, huge, strlen(huge) + 1u);
    EXPECT_EQ_INT(identity_parse(key, &ref), -EINVAL);
    return 0;
}

/* --- glob matching ------------------------------------------------------------ */

static int test_glob_match(void)
{
    EXPECT(identity_glob_match("Xbox 360 Gamepad", "xbox 360 gamepad"));
    EXPECT(identity_glob_match("xbox *", "Xbox 360 Wireless Controller"));
    EXPECT(identity_glob_match("*wireless*", "Xbox WIRELESS pad"));
    EXPECT(identity_glob_match("abc?", "abcd"));
    EXPECT(!identity_glob_match("abc?", "abc"));
    EXPECT(!identity_glob_match("abc", "abcd"));
    EXPECT(identity_glob_match("*", ""));
    EXPECT(identity_glob_match("", ""));
    EXPECT(!identity_glob_match("", "x"));
    EXPECT(identity_glob_match("a*b*c", "axxbxxc"));
    EXPECT(!identity_glob_match("a*b*c", "axxbxxd"));
    return 0;
}

/* --- identity_matches ---------------------------------------------------------- */

static int test_matches_per_scheme(void)
{
    struct vpad_identity_ref ref;
    struct vpad_device_info dev = {
        .name = "Sony Interactive Entertainment Wireless Controller",
        .phys = "usb-0:1.14:1.0/input/event7",
        .uniq = "aa:bb:cc:dd:ee:ff",
        .bustype = 3,
        .vendor = 0x054c,
        .product = 0x09cc,
    };

    EXPECT_EQ_INT(identity_parse("uniq:AA:BB:*", &ref), 0);
    EXPECT(identity_matches(&ref, &dev));
    EXPECT_EQ_INT(identity_parse("uniq:99:*", &ref), 0);
    EXPECT(!identity_matches(&ref, &dev));

    EXPECT_EQ_INT(identity_parse("path:usb-0:1.14:*/input/event*", &ref), 0);
    EXPECT(identity_matches(&ref, &dev));

    EXPECT_EQ_INT(identity_parse("name:*wireless controller", &ref), 0);
    EXPECT(identity_matches(&ref, &dev));

    EXPECT_EQ_INT(identity_parse("vidpid:054c:09cc", &ref), 0);
    EXPECT(identity_matches(&ref, &dev));
    EXPECT_EQ_INT(identity_parse("vidpid:045e:028e", &ref), 0);
    EXPECT(!identity_matches(&ref, &dev));

    /* serial: never matches without udev data (documented limitation). */
    EXPECT_EQ_INT(identity_parse("serial:12345", &ref), 0);
    EXPECT(!identity_matches(&ref, &dev));

    /* absent strings never match string schemes. */
    struct vpad_device_info bare = { .name = "", .phys = "", .uniq = "" };
    EXPECT_EQ_INT(identity_parse("name:*", &ref), 0);
    EXPECT(!identity_matches(&ref, &bare));
    EXPECT_EQ_INT(identity_parse("uniq:*", &ref), 0);
    EXPECT(!identity_matches(&ref, &bare));

    /* vidpid 0000:0000 does not match an unset device by accident only if
     * the device really is 0:0; verify exact equality semantics. */
    EXPECT_EQ_INT(identity_parse("vidpid:0000:0000", &ref), 0);
    EXPECT(!identity_matches(&ref, &dev));

    EXPECT(!identity_matches(NULL, &dev));
    EXPECT(!identity_matches(&ref, NULL));
    return 0;
}

/* --- canonical key -------------------------------------------------------------- */

static int test_canonical_precedence(void)
{
    char key[VPAD_IDENTITY_KEY_MAX];
    struct vpad_device_info dev = {
        .name = "Pad",
        .phys = "usb-1/input/event2",
        .uniq = "11:22:33",
    };
    EXPECT_EQ_INT(identity_build_canonical(&dev, key), 0);
    EXPECT(strcmp(key, "uniq:11:22:33") == 0);

    dev.uniq = "";
    EXPECT_EQ_INT(identity_build_canonical(&dev, key), 0);
    EXPECT(strcmp(key, "path:usb-1/input/event2") == 0);

    dev.phys = "";
    dev.vendor = 0x045e;
    dev.product = 0x028e;
    EXPECT_EQ_INT(identity_build_canonical(&dev, key), 0);
    EXPECT(strcmp(key, "vidpid:045e:028e") == 0);

    dev.vendor = 0;
    dev.product = 0;
    EXPECT_EQ_INT(identity_build_canonical(&dev, key), -ENODATA);
    EXPECT_EQ_INT(identity_build_canonical(NULL, key), -EINVAL);

    struct vpad_device_info dev2 = { .name = "Pad", .phys = "", .uniq = "" };
    EXPECT_EQ_INT(identity_build_canonical(&dev2, key), -ENODATA);
    return 0;
}

void suite_identity(void)
{
    RUN(test_parse_schemes);
    RUN(test_parse_vidpid);
    RUN(test_parse_errors);
    RUN(test_glob_match);
    RUN(test_matches_per_scheme);
    RUN(test_canonical_precedence);
}
