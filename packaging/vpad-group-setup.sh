#!/bin/sh
# vpad-group-setup.sh - add the installer's users to the 'vpad' group.
#
# Runs as root from the package scriptlets (dpkg postinst, RPM %post,
# pacman .install hooks) and from `make install` with an empty DESTDIR,
# right after the sysusers fragment created the group.
#
# Target users: $SUDO_USER when it names a non-root account; otherwise
# every human user (UID >= 1000 with a login-capable shell) from the
# passwd file. Membership is added with `usermod -aG vpad` only when the
# user is not a member yet, so re-runs are no-ops. RPM/pacman scriptlets
# run with a scrubbed environment, which is why the UID >= 1000 fallback
# exists at all.
#
# The 'input' group (physical /dev/input/event* reads outside a login
# session) is deliberately NOT touched: blanket membership grants every
# human user raw keyboard access. A daemon running as a systemd user
# service normally gets the physical pads through logind seat ACLs.
#
# This script never fails a package transaction: every error is a
# warning on stderr and the exit status stays 0.
#
# Test hooks (unused in production):
#   VPAD_PASSWD_FILE=...      passwd file to read instead of /etc/passwd
#   VPAD_GROUP_SETUP_DRY_RUN=1
#                             log the usermod calls instead of running them
#
# Exit codes: always 0.

set -eu

GROUP=vpad
PASSWD_FILE=${VPAD_PASSWD_FILE:-/etc/passwd}
DRY_RUN=${VPAD_GROUP_SETUP_DRY_RUN:-0}

warn() {
    echo "vpad-group-setup: warning: $1" >&2
}

# Ensure the group exists: Arch only applies sysusers fragments when the
# systemd package is (re)installed or at next boot, so the group may be
# missing right after a vpad package install.
if ! getent group "$GROUP" >/dev/null 2>&1; then
    if ! groupadd "$GROUP" 2>/dev/null; then
        warn "group '$GROUP' is missing and groupadd failed;" \
            "create it with 'groupadd $GROUP' and add users manually"
        exit 0
    fi
fi

# Enumerate the target users: SUDO_USER first, then human accounts.
users=""
if [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != "root" ]; then
    users=$SUDO_USER
else
    # Human users: UID >= 1000 (distro convention for non-system
    # accounts) with a login-capable shell (not nologin/false).
    users=$(awk -F: '$3 >= 1000 && $7 !~ /(nologin|false)$/ { print $1 }' \
        "$PASSWD_FILE" 2>/dev/null || true)
    # 'nobody' is UID >= 1000 on some distros and never a daemon user.
    users=$(printf '%s\n' "$users" | grep -vx nobody || true)
fi

if [ -z "$users" ]; then
    warn "no target user found (SUDO_USER unset and no human account in" \
        "$PASSWD_FILE);" "add daemon users manually with" \
        "'usermod -aG $GROUP <user>'"
    exit 0
fi

# Existing members, so re-runs and pre-existing membership are no-ops.
members=$(getent group "$GROUP" | awk -F: '{ print $4 }' | tr ',' '\n')

added=""
for user in $users; do
    if printf '%s\n' "$members" | grep -qxF "$user"; then
        continue
    fi
    if [ "$DRY_RUN" = 1 ]; then
        echo "vpad-group-setup: dry-run: usermod -aG $GROUP $user"
    elif ! command -v usermod >/dev/null 2>&1; then
        warn "usermod not found; add daemon users manually with" \
            "'usermod -aG $GROUP <user>'"
        break
    elif ! usermod -aG "$GROUP" "$user" 2>/dev/null; then
        warn "usermod -aG $GROUP $user failed; add the user manually"
        continue
    fi
    added="$added $user"
done

if [ -n "$added" ]; then
    echo "vpad-group-setup: added to the '$GROUP' group:$added"
else
    echo "vpad-group-setup: all target users are already in the '$GROUP' group."
fi
echo "vpad-group-setup: the new membership applies at the next login."
echo "vpad-group-setup: the systemd user service starts with the groups from"
echo "vpad-group-setup: login time, so log out and back in before enabling it:"
echo "vpad-group-setup: 'systemctl --user enable --now vpad.service'."
echo "vpad-group-setup: optional, for physical pad access outside a login"
echo "vpad-group-setup: session: usermod -aG input <user>."
exit 0
