/* ipc.h - daemon query socket and the live-status protocol.
 * Line-oriented text protocol over an AF_UNIX SOCK_STREAM listener; the
 * versioned specification is pinned in docs/ARCHITECTURE.md §4.6.
 * Public interface only. */
#ifndef VPAD_IPC_H
#define VPAD_IPC_H

#include "config/config.h"
#include "virtual/identity.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Protocol version carried in the status reply header. Bump on any
 * incompatible framing or field change (§4.6). */
#define VPAD_IPC_PROTO_VERSION 1u

/* Request line cap, including the terminating newline. Longer requests
 * are rejected with an error line (the connection is then closed). */
#define VPAD_IPC_REQ_MAX 64u

/* Fixed response buffer size. ipc_format_status() fails with -ENOSPC
 * when a snapshot would not fit; the daemon never allocates here. */
#define VPAD_IPC_RESP_MAX 32768u

/* Verbs accepted in a request line (lowercase, verbatim). */
enum vpad_ipc_cmd {
    VPAD_IPC_CMD_STATUS = 0,
};

/* One slot row of the daemon status snapshot (§4.6). */
struct vpad_status_slot {
    uint32_t index;                    /* 1-based slot number */
    char pad_name[64];                 /* "vpad Slot N" (§5.1) */
    uint16_t vendor;                   /* 0x045e */
    uint16_t product;                  /* 0x028e */
    uint16_t version;                  /* 0x0114 + (index - 1) */
    char pad_phys[64];                 /* "vpad/slotN" */
    bool bound;                        /* a physical source is attached */
    char source_name[64];              /* EVIOCGNAME of the bound unit */
    char identity_key[VPAD_IDENTITY_KEY_MAX]; /* canonical key (§4.4),
                                               * empty when none exists */
    char profile[VPAD_NAME_MAX];       /* active mapping profile name */
};

/* Full status table served by the daemon: one row per configured slot. */
struct vpad_status_snapshot {
    uint32_t n_slots;
    struct vpad_status_slot slots[VPAD_MAX_SLOTS];
};

/* Daemon-side query socket. Fixed-size context, no heap. */
struct ipc_server {
    int fd;                            /* listener fd, -1 when closed */
    char path[VPAD_SOCKET_PATH_MAX + 1];
};

/* Opens the listener: creates missing parent directories (mode 0700),
 * binds, chmods the socket 0600 and listens (backlog 4, nonblocking).
 * Stale socket handling: when bind fails with EADDRINUSE, a probe
 * connect tells whether the endpoint is alive - a live listener yields
 * -EADDRINUSE (another daemon is running), a dead one (refused or not a
 * socket) is unlinked and the bind is retried once. Returns 0 or
 * negative errno (-EINVAL, -ENAMETOOLONG, -EADDRINUSE, ...). */
int ipc_server_open(struct ipc_server *srv, const char *path);

/* Handles at most one client connection: accept, read one request line
 * (bounded by VPAD_IPC_REQ_MAX with SO_RCVTIMEO), answer and close.
 * Concurrent clients are serialized by the caller (one serve per epoll
 * wakeup). Mid-request disconnects close quietly and return 0. Returns
 * 0 (nothing to do or handled) or a negative errno worth logging. */
int ipc_server_serve(const struct ipc_server *srv,
                     const struct vpad_status_snapshot *snap);

/* Closes the listener and unlinks the socket path. Safe when closed. */
void ipc_server_close(struct ipc_server *srv);

/* Client side used by `vpad list`: connect, send one request line, read
 * the whole response into out (NUL-terminated, bounded). connect()
 * errors map through (-ENOENT: no socket file; -ECONNREFUSED: stale
 * socket file or dead daemon; -ENAMETOOLONG: overlong path). Read
 * timeouts yield -ETIMEDOUT, oversized responses -EMSGSIZE. */
int ipc_client_query(const char *path, const char *request,
                     char *out, size_t out_size, size_t *out_len);

/* --- pure protocol helpers (unit-testable without sockets) ----------- */

/* Validates one request line (NUL-terminated, newline stripped).
 * Returns the verb (>= 0) or -EINVAL. */
int ipc_parse_request(const char *line);

/* Serializes a snapshot into out (§4.6 framing). *out_len receives the
 * length on success. Returns 0, -EINVAL or -ENOSPC. */
int ipc_format_status(const struct vpad_status_snapshot *snap,
                      char *out, size_t out_size, size_t *out_len);

/* Strict parser for a formatted status reply. Validates the version
 * header, field order, quoting and escapes. Returns 0, -EINVAL or
 * -EBADMSG (malformed/oversized reply). */
int ipc_parse_status(const char *text, struct vpad_status_snapshot *out);

#endif /* VPAD_IPC_H */
