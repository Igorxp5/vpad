/* util.c - shared helpers implementation. */
#include "core/util.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

char *util_trim(char *text)
{
    if (text == NULL) {
        return NULL;
    }
    char *start = text;
    while (*start != '\0' && isspace((unsigned char)*start)) {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0 && isspace((unsigned char)start[len - 1])) {
        len--;
    }
    start[len] = '\0';
    return start;
}

bool util_str_ieq(const char *a, const char *b)
{
    if (a == b) {
        return true;
    }
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

bool util_str_ieq_n(const char *a, const char *b, size_t n)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

void util_str_lower(char *text)
{
    if (text == NULL) {
        return;
    }
    for (; *text != '\0'; text++) {
        *text = (char)tolower((unsigned char)*text);
    }
}

int util_parse_u32(const char *text, uint32_t *out)
{
    if (text == NULL || out == NULL || *text == '\0') {
        return -1;
    }
    /* strtoul() accepts a leading sign and whitespace; reject both so the
     * accepted grammar is strictly unsigned decimal digits. */
    if (!isdigit((unsigned char)*text)) {
        return -1;
    }

    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (errno == ERANGE || end == text || *end != '\0') {
        return -1;
    }
    if (value > (unsigned long)UINT32_MAX) {
        return -1;
    }
    *out = (uint32_t)value;
    return 0;
}

int util_parse_i32(const char *text, int32_t *out)
{
    if (text == NULL || out == NULL || *text == '\0') {
        return -1;
    }
    /* strtol() accepts leading whitespace; reject it explicitly so the
     * accepted grammar is an optional sign followed by digits only. */
    if (*text != '-' && *text != '+' && !isdigit((unsigned char)*text)) {
        return -1;
    }

    errno = 0;
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (errno == ERANGE || end == text || *end != '\0') {
        return -1;
    }
    if (value < (long)INT32_MIN || value > (long)INT32_MAX) {
        return -1;
    }
    *out = (int32_t)value;
    return 0;
}
