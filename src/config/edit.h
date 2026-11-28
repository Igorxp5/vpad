/* edit.h - INI text editing for the attach/map CLI (docs/ARCHITECTURE.md
 * §4.7). Pure text transforms: the caller reads and writes the file.
 * Public interface only. */
#ifndef VPAD_CONFIG_EDIT_H
#define VPAD_CONFIG_EDIT_H

#include <stdbool.h>
#include <stddef.h>

/* Largest config file the editor can process in memory. */
#define VPAD_EDIT_CONTENT_MAX (64u * 1024u)

/* Non-negative results of a successful edit. */
enum config_edit_result {
    CONFIG_EDIT_APPENDED = 0, /* the section did not exist and was added */
    CONFIG_EDIT_UPDATED,      /* the existing section was rewritten */
    CONFIG_EDIT_UNCHANGED,    /* section exists, replace = false: untouched */
};

/* Upsert `[device "<key>"]` with a `profile = <profile>` line.
 * Existing keys inside the section (for example `slot =`) are preserved.
 * With replace = false an existing section is left untouched
 * (CONFIG_EDIT_UNCHANGED). key must parse as an identity key and contain
 * no quote character; profile must be a [A-Za-z0-9._-]+ name.
 * Writes the full new file text to dst. Returns a config_edit_result or a
 * negative errno (-EINVAL, -ERANGE when dst is too small, -EFBIG when the
 * input has too many lines). *out_had_section (optional) reports whether
 * the input already contained the section. */
int config_edit_device(char *dst, size_t dst_size, const char *content,
                       const char *key, const char *profile, bool replace,
                       bool *out_had_section);

/* Upsert `[profile:<name>]` with the given body lines (each rendered as
 * written, in order). With replace = true the body of an existing section
 * is replaced; with false it is left untouched. Returns a
 * config_edit_result or a negative errno as config_edit_device(). */
int config_edit_profile(char *dst, size_t dst_size, const char *content,
                        const char *name, const char *const *lines,
                        size_t n_lines, bool replace, bool *out_had_section);

#endif /* VPAD_CONFIG_EDIT_H */
