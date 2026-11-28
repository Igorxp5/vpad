/* test_edit.c - config editor: section upsert, key preservation,
 * no-overwrite mode, validation and overflow error paths. Pure text
 * transforms: no files involved. */
#include "config/edit.h"
#include "test.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

static char out[8192];

/* --- config_edit_device ---------------------------------------------------- */

static int edit_append_to_empty(void)
{
    bool had = true;
    int rc = config_edit_device(out, sizeof(out), "", "vidpid:045e:028e",
                                "xbox360", false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_APPENDED);
    EXPECT(!had);
    EXPECT_EQ_INT(strcmp(out, "[device \"vidpid:045e:028e\"]\n"
                              "profile = xbox360\n"), 0);
    return 0;
}

static int edit_append_preserves_content(void)
{
    const char *in = "[general]\nslots = 4\n\n# a comment\n"
                     "[profile:xbox360]\nmatch = vidpid:045e:028e\n";
    bool had = true;
    int rc = config_edit_device(out, sizeof(out), in, "name:Gamepad", "gp",
                                false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_APPENDED);
    EXPECT(!had);
    EXPECT(strstr(out, "[general]\nslots = 4\n") != NULL);
    EXPECT(strstr(out, "# a comment\n") != NULL);
    EXPECT(strstr(out, "\n[device \"name:Gamepad\"]\nprofile = gp\n")
           != NULL);
    return 0;
}

static int edit_update_keeps_other_keys(void)
{
    const char *in = "[general]\nslots = 2\n"
                     "[device \"path:usb1\"]\nslot = 3\nProfile = old\n"
                     "[profile:kept]\nb = BTN_EAST\n";
    bool had = false;
    int rc = config_edit_device(out, sizeof(out), in, "path:usb1", "new",
                                true, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_UPDATED);
    EXPECT(had);
    /* header normalized, profile key replaced in place (case-insensitive
     * match), slot key preserved */
    EXPECT(strstr(out, "[device \"path:usb1\"]\nprofile = new\nslot = 3\n")
           != NULL);
    EXPECT(strstr(out, "Profile = old") == NULL);
    EXPECT(strstr(out, "[general]\nslots = 2\n") != NULL);
    EXPECT(strstr(out, "[profile:kept]\nb = BTN_EAST\n") != NULL);
    return 0;
}

static int edit_update_inserts_missing_profile_key(void)
{
    const char *in = "[device \"path:usb1\"]\nslot = 2\n";
    bool had = false;
    int rc = config_edit_device(out, sizeof(out), in, "path:usb1", "p1",
                                true, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_UPDATED);
    EXPECT(had);
    EXPECT_EQ_INT(strcmp(out, "[device \"path:usb1\"]\nprofile = p1\n"
                              "slot = 2\n"), 0);
    return 0;
}

static int edit_no_replace_leaves_section_untouched(void)
{
    const char *in = "[device \"path:usb1\"]\nprofile = keep\nslot = 4\n";
    bool had = false;
    int rc = config_edit_device(out, sizeof(out), in, "path:usb1", "other",
                                false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_UNCHANGED);
    EXPECT(had);
    EXPECT(strstr(out, "profile = keep") != NULL);
    EXPECT(strstr(out, "other") == NULL);
    return 0;
}

static int edit_matches_exact_key_only(void)
{
    const char *in = "[device \"path:usb1\"]\nprofile = keep\n";
    bool had = true;
    int rc = config_edit_device(out, sizeof(out), in, "path:usb2", "p",
                                false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_APPENDED);
    EXPECT(!had);
    EXPECT(strstr(out, "[device \"path:usb1\"]\nprofile = keep\n") != NULL);
    EXPECT(strstr(out, "[device \"path:usb2\"]") != NULL);
    return 0;
}

static int edit_normalizes_trailing_newline(void)
{
    bool had = false;
    int rc = config_edit_device(out, sizeof(out), "[general]\nslots = 1",
                                "vidpid:045e:028e", "p", false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_APPENDED);
    size_t len = strlen(out);
    EXPECT(len > 0u);
    EXPECT_EQ_INT(out[len - 1u], '\n');
    EXPECT(out[len - 2u] != '\n');
    return 0;
}

/* --- config_edit_profile --------------------------------------------------- */

static int edit_profile_append_and_replace(void)
{
    const char *lines1[] = { "match = path:usb1", "a = BTN_SOUTH" };
    bool had = true;
    int rc = config_edit_profile(out, sizeof(out), "[general]\nslots = 1\n",
                                 "mygp", lines1, 2u, false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_APPENDED);
    EXPECT(!had);
    EXPECT(strstr(out, "\n[profile:mygp]\nmatch = path:usb1\na = BTN_SOUTH\n")
           != NULL);

    const char *lines2[] = { "a = BTN_EAST" };
    char in[8192];
    snprintf(in, sizeof(in), "%s", out);
    had = false;
    rc = config_edit_profile(out, sizeof(out), in, "mygp", lines2, 1u, true,
                             &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_UPDATED);
    EXPECT(had);
    EXPECT(strstr(out, "[profile:mygp]\na = BTN_EAST\n") != NULL);
    EXPECT(strstr(out, "BTN_SOUTH") == NULL);
    EXPECT(strstr(out, "[general]\nslots = 1\n") != NULL);
    return 0;
}

static int edit_profile_no_replace(void)
{
    const char *in = "[profile:mygp]\na = BTN_SOUTH\n";
    const char *lines[] = { "a = BTN_EAST" };
    bool had = false;
    int rc = config_edit_profile(out, sizeof(out), in, "mygp", lines, 1u,
                                 false, &had);
    EXPECT_EQ_INT(rc, CONFIG_EDIT_UNCHANGED);
    EXPECT(had);
    EXPECT(strstr(out, "BTN_SOUTH") != NULL);
    EXPECT(strstr(out, "BTN_EAST") == NULL);
    return 0;
}

/* --- error paths ------------------------------------------------------------- */

static int edit_rejects_bad_names(void)
{
    bool had = false;
    EXPECT_EQ_INT(config_edit_device(out, sizeof(out), "", "not a key", "p",
                                     false, &had), -EINVAL);
    EXPECT_EQ_INT(config_edit_device(out, sizeof(out), "", "name:x", "bad "
                                     "name", false, &had), -EINVAL);
    EXPECT_EQ_INT(config_edit_device(out, sizeof(out), "", "name:x\"y", "p",
                                     false, &had), -EINVAL);
    const char *lines[] = { "a = BTN_SOUTH" };
    EXPECT_EQ_INT(config_edit_profile(out, sizeof(out), "", "bad/name", lines,
                                      1u, false, &had), -EINVAL);
    return 0;
}

static int edit_rejects_bad_body_lines(void)
{
    bool had = false;
    const char *bad1[] = { "has\nnewline" };
    const char *bad2[] = { "" };
    EXPECT_EQ_INT(config_edit_profile(out, sizeof(out), "", "p", bad1, 1u,
                                      false, &had), -EINVAL);
    EXPECT_EQ_INT(config_edit_profile(out, sizeof(out), "", "p", bad2, 1u,
                                      false, &had), -EINVAL);
    return 0;
}

static int edit_reports_small_destination(void)
{
    bool had = false;
    char small[16];
    int rc = config_edit_device(small, sizeof(small), "", "vidpid:045e:028e",
                                "profile-with-long-name", false, &had);
    EXPECT_EQ_INT(rc, -ERANGE);
    return 0;
}

void suite_config_edit(void)
{
    RUN(edit_append_to_empty);
    RUN(edit_append_preserves_content);
    RUN(edit_update_keeps_other_keys);
    RUN(edit_update_inserts_missing_profile_key);
    RUN(edit_no_replace_leaves_section_untouched);
    RUN(edit_matches_exact_key_only);
    RUN(edit_normalizes_trailing_newline);
    RUN(edit_profile_append_and_replace);
    RUN(edit_profile_no_replace);
    RUN(edit_rejects_bad_names);
    RUN(edit_rejects_bad_body_lines);
    RUN(edit_reports_small_destination);
}
