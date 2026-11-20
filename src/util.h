/* util.h - small shared string/number helpers. Public interface only. */
#ifndef VPAD_UTIL_H
#define VPAD_UTIL_H

#include <stdbool.h>
#include <stdint.h>

/* Trims leading/trailing ASCII whitespace in place; returns the text. */
char *util_trim(char *text);

/* Case-insensitive equality (ASCII). NULL inputs are not equal unless
 * both are NULL. */
bool util_str_ieq(const char *a, const char *b);

/* Lowercases an ASCII string in place. */
void util_str_lower(char *text);

/* Parses a strict unsigned decimal integer (no sign, no surrounding
 * spaces, no trailing characters). Returns 0 on success and stores the
 * value, -1 on any invalid input or overflow past UINT32_MAX. */
int util_parse_u32(const char *text, uint32_t *out);

#endif /* VPAD_UTIL_H */
