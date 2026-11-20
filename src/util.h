/* util.h - small shared string/number helpers. Public interface only. */
#ifndef VPAD_UTIL_H
#define VPAD_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Trims leading/trailing ASCII whitespace in place; returns the text. */
char *util_trim(char *text);

/* Case-insensitive equality (ASCII). NULL inputs are not equal unless
 * both are NULL. */
bool util_str_ieq(const char *a, const char *b);

/* Case-insensitive comparison of exactly the first n bytes of a with the
 * (NUL-terminated, length <= n) literal b; a must have at least n bytes. */
bool util_str_ieq_n(const char *a, const char *b, size_t n);

/* Lowercases an ASCII string in place. */
void util_str_lower(char *text);

/* Parses a strict unsigned decimal integer (no sign, no surrounding
 * spaces, no trailing characters). Returns 0 on success and stores the
 * value, -1 on any invalid input or overflow past UINT32_MAX. */
int util_parse_u32(const char *text, uint32_t *out);

/* Parses a strict signed decimal integer (optional leading '-' or '+',
 * no surrounding spaces, no trailing characters). Returns 0 on success
 * and stores the value, -1 on any invalid input or overflow past int32. */
int util_parse_i32(const char *text, int32_t *out);

#endif /* VPAD_UTIL_H */
