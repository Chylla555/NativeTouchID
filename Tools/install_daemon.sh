#!/bin/bash
set -euo pipefail

LABEL="com.lzhoang2801.ntidd"
DAEMON_DEST="/usr/local/libexec/ntidd"
CTL_DEST="/usr/local/bin/ntidctl"
PLIST_DEST="/Library/LaunchDaemons/${LABEL}.plist"
SOCKET_PATH="/var/run/ntid.sock"
LOG_PATH="/var/log/ntidd.log"

usage() {
    echo "Usage: $0 [--debug]" >&2
}

DEBUG=0
for arg in "$@"; do
    case "${arg}" in
        --debug|debug)
            DEBUG=1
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

SCRIPT_DIR="$(cd "$(dirname "${SCRIPT_PATH}")" && pwd)"
ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

find_binary() {
    local name="$1"
    local config
    if [ -x "${SCRIPT_DIR}/${name}" ]; then
        printf '%s\n' "${SCRIPT_DIR}/${name}"
        return 0
    fi
    if [ "${DEBUG}" -eq 1 ]; then
        for config in Debug Release; do
            if [ -x "${ROOT}/build/${config}/${name}/${name}" ]; then
                printf '%s\n' "${ROOT}/build/${config}/${name}/${name}"
                return 0
            fi
        done
    else
        for config in Release Debug; do
            if [ -x "${ROOT}/build/${config}/${name}/${name}" ]; then
                printf '%s\n' "${ROOT}/build/${config}/${name}/${name}"
                return 0
            fi
        done
    fi
    return 1
}

find_plist() {
    if [ -f "${SCRIPT_DIR}/${LABEL}.plist" ]; then
        printf '%s\n' "${SCRIPT_DIR}/${LABEL}.plist"
        return 0
    fi
    if [ -f "${ROOT}/NativeTouchID/daemon/${LABEL}.plist" ]; then
        printf '%s\n' "${ROOT}/NativeTouchID/daemon/${LABEL}.plist"
        return 0
    fi
    return 1
}

NTIDD_SRC="$(find_binary ntidd)" || {
    echo "ntidd binary not found (checked Tools/ and build/Release|Debug/ntidd)" >&2
    exit 1
}
NTIDCTL_SRC="$(find_binary ntidctl)" || {
    echo "ntidctl binary not found (checked Tools/ and build/Release|Debug/ntidctl)" >&2
    exit 1
}
PLIST_SRC="$(find_plist)" || {
    echo "daemon plist ${LABEL}.plist not found" >&2
    exit 1
}

/usr/bin/plutil -lint "${PLIST_SRC}" >/dev/null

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

/usr/bin/install -d -o root -g wheel -m 0755 /usr/local/libexec /usr/local/bin
/usr/bin/install -o root -g wheel -m 0755 "${NTIDD_SRC}" "${DAEMON_DEST}"
/usr/bin/install -o root -g wheel -m 0755 "${NTIDCTL_SRC}" "${CTL_DEST}"
/usr/bin/install -o root -g wheel -m 0644 "${PLIST_SRC}" "${PLIST_DEST}"

if [ "${DEBUG}" -eq 1 ]; then
    PB="/usr/libexec/PlistBuddy"
    "${PB}" -c "Delete :StandardOutPath" "${PLIST_DEST}" >/dev/null 2>&1 || true
    "${PB}" -c "Delete :StandardErrorPath" "${PLIST_DEST}" >/dev/null 2>&1 || true
    "${PB}" -c "Add :StandardOutPath string ${LOG_PATH}" "${PLIST_DEST}"
    "${PB}" -c "Add :StandardErrorPath string ${LOG_PATH}" "${PLIST_DEST}"
    "${PB}" -c "Add :ProgramArguments: string --verbose" "${PLIST_DEST}"
    /usr/bin/plutil -lint "${PLIST_DEST}" >/dev/null
    /usr/bin/touch "${LOG_PATH}"
    /bin/chmod 0644 "${LOG_PATH}"
    /usr/sbin/chown root:wheel "${LOG_PATH}"
fi

/bin/rm -f "${SOCKET_PATH}"

if ! /bin/launchctl bootstrap system "${PLIST_DEST}"; then
    echo "Failed to bootstrap ${LABEL}" >&2
    exit 1
fi

if ! /bin/launchctl print "system/${LABEL}" >/dev/null 2>&1; then
    echo "Installed files but ${LABEL} is not loaded" >&2
    exit 1
fi

echo "installed -> ntidd ${DAEMON_DEST}"
echo "installed -> ntidctl ${CTL_DEST}"
echo "installed -> $(/usr/bin/basename "${PLIST_DEST}") ${PLIST_DEST}"
if [ "${DEBUG}" -eq 1 ]; then
    echo "installed -> $(/usr/bin/basename "${LOG_PATH}") ${LOG_PATH}"
fi
echo "All daemons have been successfully installed."
