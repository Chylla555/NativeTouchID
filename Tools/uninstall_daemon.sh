#!/bin/bash
set -euo pipefail

LABEL="com.lzhoang2801.ntidd"
PLIST_DEST="/Library/LaunchDaemons/${LABEL}.plist"
DAEMON_DEST="/usr/local/libexec/ntidd"
CTL_DEST="/usr/local/bin/ntidctl"
SOCKET_PATH="/var/run/ntid.sock"
STORE_DIR="/var/db/NativeTouchID"
LOG_PATH="/var/log/ntidd.log"

usage() {
    echo "Usage: $0 [--purge]" >&2
}

PURGE=0
for arg in "$@"; do
    case "${arg}" in
        --purge)
            PURGE=1
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            usage
            exit 1
            ;;
    esac
done

SCRIPT_PATH="${BASH_SOURCE[0]}"
if [ "${SCRIPT_PATH#/}" = "${SCRIPT_PATH}" ]; then
    SCRIPT_PATH="$(pwd)/${SCRIPT_PATH}"
fi

if [ "$(id -u)" -ne 0 ]; then
    exec /usr/bin/sudo -- "${SCRIPT_PATH}" "$@"
fi

if /bin/launchctl print "system/${LABEL}" >/dev/null 2>&1; then
    /bin/launchctl bootout "system/${LABEL}" >/dev/null 2>&1 || true
    for _ in 1 2 3 4 5 6 7 8 9 10; do
        if ! /bin/launchctl print "system/${LABEL}" >/dev/null 2>&1; then
            break
        fi
        /bin/sleep 0.2
    done
    if /bin/launchctl print "system/${LABEL}" >/dev/null 2>&1; then
        echo "Failed to stop existing ${LABEL} service" >&2
        exit 1
    fi
fi

/bin/rm -f "${PLIST_DEST}" "${DAEMON_DEST}" "${CTL_DEST}" "${SOCKET_PATH}"

if [ "${PURGE}" -eq 1 ]; then
    /bin/rm -rf "${STORE_DIR}"
    /bin/rm -f "${LOG_PATH}"
fi

echo "remove -> $(/usr/bin/basename "${PLIST_DEST}") ${PLIST_DEST}"
echo "remove -> $(/usr/bin/basename "${DAEMON_DEST}") ${DAEMON_DEST}"
echo "remove -> $(/usr/bin/basename "${CTL_DEST}") ${CTL_DEST}"
echo "remove -> $(/usr/bin/basename "${SOCKET_PATH}") ${SOCKET_PATH}"
if [ "${PURGE}" -eq 1 ]; then
    echo "remove -> $(/usr/bin/basename "${STORE_DIR}") ${STORE_DIR}"
    echo "remove -> $(/usr/bin/basename "${LOG_PATH}") ${LOG_PATH}"
fi
echo "All daemons have been successfully removed."
