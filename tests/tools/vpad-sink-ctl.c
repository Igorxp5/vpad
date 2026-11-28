/* vpad-sink-ctl - test/inspection tool for the vpad_ctl kernel sink.
 *
 * Talks to the module's control node with the shared ABI records (see
 * src/kernel/vpad_ctl_uapi.h). It exists because persistent pads outlive
 * every daemon by design and have no sysfs uevent parent: this tool is
 * how the test suite cleans up pads it created and verifies that a pad
 * survived a daemon restart (stable QUERY birth time) without parsing
 * kernel logs.
 *
 * Usage:
 *   vpad-sink-ctl [--path NODE] query SLOT
 *   vpad-sink-ctl [--path NODE] destroy SLOT
 *
 * Exit codes: 0 present/destroyed, 2 slot absent, 1 usage or I/O error.
 */

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "vpad_ctl_uapi.h"

#define QUERY_TIMEOUT_MS 5000

static void usage(void)
{
    fprintf(stderr,
            "usage: vpad-sink-ctl [--path NODE] query SLOT\n"
            "       vpad-sink-ctl [--path NODE] destroy SLOT\n");
}

/* Send one record; the module consumes whole 440-byte records. */
static int put_record(int fd, const union vpad_ctl_any *rec)
{
    ssize_t written = write(fd, rec, VPAD_CTL_RECORD_SIZE);

    if (written != (ssize_t)VPAD_CTL_RECORD_SIZE) {
        fprintf(stderr, "vpad-sink-ctl: write failed: %s\n",
                strerror(written < 0 ? errno : EIO));
        return -1;
    }
    return 0;
}

/* Read one record with a bounded wait (a wedged module must never hang
 * the suite). Returns 0 on success. */
static int get_record(int fd, union vpad_ctl_any *out)
{
    unsigned int waited_ms = 0;

    while (waited_ms < QUERY_TIMEOUT_MS) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int rc = poll(&pfd, 1, 100);

        if (rc < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "vpad-sink-ctl: poll failed: %s\n",
                    strerror(errno));
            return -1;
        }
        if (rc > 0) {
            ssize_t n = read(fd, out, VPAD_CTL_RECORD_SIZE);

            if (n == (ssize_t)VPAD_CTL_RECORD_SIZE)
                return 0;
            fprintf(stderr, "vpad-sink-ctl: read failed: %s\n",
                    strerror(n < 0 ? errno : EIO));
            return -1;
        }
        waited_ms += 100;
    }
    fprintf(stderr, "vpad-sink-ctl: no answer from the module within %u ms\n",
            QUERY_TIMEOUT_MS);
    return -1;
}

static int cmd_query(int fd, unsigned int slot)
{
    union vpad_ctl_any rec;

    memset(&rec, 0, sizeof(rec));
    rec.query.type = VPAD_CTL_REC_QUERY;
    rec.query.slot = (__u8)slot;
    if (put_record(fd, &rec) != 0)
        return 1;

    memset(&rec, 0, sizeof(rec));
    if (get_record(fd, &rec) != 0)
        return 1;
    if (rec.hdr.type != VPAD_CTL_REC_QUERY_RESULT) {
        fprintf(stderr, "vpad-sink-ctl: module sent record type %u, "
                "expected a query result\n", (unsigned int)rec.hdr.type);
        return 1;
    }
    if (rec.query_result.slot != (__u8)slot) {
        fprintf(stderr, "vpad-sink-ctl: query answer for slot %u, "
                "asked for %u\n", (unsigned int)rec.query_result.slot, slot);
        return 1;
    }
    if (rec.query_result.result == -ENODEV) {
        printf("slot=%u absent\n", slot);
        return 2;
    }
    if (rec.query_result.result != 0) {
        fprintf(stderr, "vpad-sink-ctl: query failed: %s\n",
                strerror((int)(-rec.query_result.result)));
        return 1;
    }
    printf("slot=%u present name='%s' phys='%s' ids=%04x:%04x:%04x:%04x "
           "birth_ms=%llu\n",
           slot, (const char *)rec.query_result.name,
           (const char *)rec.query_result.phys,
           (unsigned int)rec.query_result.bustype,
           (unsigned int)rec.query_result.vendor,
           (unsigned int)rec.query_result.product,
           (unsigned int)rec.query_result.version,
           (unsigned long long)rec.query_result.birth_ms);
    return 0;
}

static int cmd_destroy(int fd, unsigned int slot)
{
    union vpad_ctl_any rec;

    memset(&rec, 0, sizeof(rec));
    rec.destroy.type = VPAD_CTL_REC_DESTROY;
    rec.destroy.slot = (__u8)slot;
    if (put_record(fd, &rec) != 0)
        return 1;
    printf("slot=%u destroy sent\n", slot);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = VPAD_CTL_DEVICE_NODE;
    const char *cmd = NULL;
    long slot;
    int fd;

    if (argc >= 2 && strcmp(argv[1], "--path") == 0) {
        if (argc < 3) {
            usage();
            return 1;
        }
        path = argv[2];
        argc -= 2;
        argv += 2;
    }
    if (argc != 3) {
        usage();
        return 1;
    }
    cmd = argv[1];
    errno = 0;
    slot = strtol(argv[2], NULL, 10);
    if (errno != 0 || slot < 1 || slot > UINT8_MAX) {
        fprintf(stderr, "vpad-sink-ctl: invalid slot '%s' "
                "(expected integer 1..255)\n", argv[2]);
        return 1;
    }

    fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "vpad-sink-ctl: cannot open '%s': %s\n", path,
                strerror(errno));
        return 1;
    }

    int rc;

    if (strcmp(cmd, "query") == 0)
        rc = cmd_query(fd, (unsigned int)slot);
    else if (strcmp(cmd, "destroy") == 0)
        rc = cmd_destroy(fd, (unsigned int)slot);
    else {
        fprintf(stderr, "vpad-sink-ctl: unknown command '%s'\n", cmd);
        rc = 1;
    }

    if (close(fd) != 0)
        fprintf(stderr, "vpad-sink-ctl: close failed: %s\n", strerror(errno));
    return rc;
}
