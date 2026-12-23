#!/bin/bash
set -euo pipefail

PAM_SUDO="/etc/pam.d/sudo"
PAM_LOCAL="/etc/pam.d/sudo_local"
PAM_TID_MODULE="/usr/lib/pam/pam_tid.so.2"
AUTH_LINE="auth       sufficient     pam_tid.so"
MARKER_COMMENT="# Touch ID for sudo (added by NativeTouchID-ELAN7001-SPI)"
PAM_TID_PATTERN='^[[:space:]]*auth[[:space:]]+.*pam_tid\.so(\.2)?([[:space:]]|$)'

usage() {
    echo "Usage: $0 [--enable|--disable|--status]" >&2
}

ACTION=""
for arg in "$@"; do
    case "${arg}" in
        --enable)
            if [ -n "${ACTION}" ]; then
                usage
                exit 1
            fi
            ACTION="enable"
            ;;
        --disable)
            if [ -n "${ACTION}" ]; then
                usage
                exit 1
            fi
            ACTION="disable"
            ;;
        --status)
            if [ -n "${ACTION}" ]; then
                usage
                exit 1
            fi
            ACTION="status"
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

if [ -z "${ACTION}" ]; then
    ACTION="enable"
fi

SCRIPT_PATH="${BASH_SOURCE[0]}"
if [ "${SCRIPT_PATH#/}" = "${SCRIPT_PATH}" ]; then
    SCRIPT_PATH="$(pwd)/${SCRIPT_PATH}"
fi

if [ "${ACTION}" != "status" ] && [ "$(id -u)" -ne 0 ]; then
    exec /usr/bin/sudo -- "${SCRIPT_PATH}" "$@"
fi

is_enabled() {
    [ -f "${PAM_LOCAL}" ] && /usr/bin/grep -Eq "${PAM_TID_PATTERN}" "${PAM_LOCAL}"
}

status() {
    if is_enabled; then
        echo "enabled -> pam_tid.so ${PAM_LOCAL}"
        return 0
    fi
    echo "disabled -> pam_tid.so ${PAM_LOCAL}"
    return 0
}

if [ "${ACTION}" = "status" ]; then
    status
    exit 0
fi

if [ "${ACTION}" = "disable" ]; then
    if ! is_enabled; then
        echo "disabled -> pam_tid.so ${PAM_LOCAL}"
        echo "Touch ID for sudo is already disabled."
        exit 0
    fi

    TMP_FILE="$(/usr/bin/mktemp "${PAM_LOCAL}.XXXXXX")"
    cleanup() {
        if [ -n "${TMP_FILE}" ] && [ -e "${TMP_FILE}" ]; then
            /bin/rm -f "${TMP_FILE}"
        fi
    }
    trap cleanup EXIT

    /usr/bin/awk -v marker="${MARKER_COMMENT}" '
        /^[[:space:]]*auth[[:space:]]+.*pam_tid\.so(\.2)?([[:space:]]|$)/ { next }
        index($0, marker) > 0 { next }
        { print }
    ' "${PAM_LOCAL}" > "${TMP_FILE}"

    if ! /usr/bin/grep -Eq '^[[:space:]]*[^#[:space:]]' "${TMP_FILE}"; then
        /bin/rm -f "${PAM_LOCAL}"
        /bin/rm -f "${TMP_FILE}"
        TMP_FILE=""
        echo "removed -> sudo_local ${PAM_LOCAL}"
        echo "Touch ID for sudo has been successfully disabled."
        exit 0
    fi

    /usr/sbin/chown root:wheel "${TMP_FILE}"
    /bin/chmod 0644 "${TMP_FILE}"
    /bin/mv -f "${TMP_FILE}" "${PAM_LOCAL}"
    TMP_FILE=""

    echo "updated -> sudo_local ${PAM_LOCAL}"
    echo "Touch ID for sudo has been successfully disabled."
    exit 0
fi

if [ ! -f "${PAM_SUDO}" ]; then
    echo "Missing ${PAM_SUDO}; cannot enable Touch ID for sudo" >&2
    exit 1
fi

if ! /usr/bin/grep -Eq '^[[:space:]]*auth[[:space:]]+include[[:space:]]+sudo_local([[:space:]]|$)' "${PAM_SUDO}"; then
    echo "${PAM_SUDO} does not include sudo_local; cannot enable Touch ID for sudo" >&2
    exit 1
fi

if [ ! -e "${PAM_TID_MODULE}" ]; then
    echo "Missing ${PAM_TID_MODULE}; Touch ID PAM module is unavailable" >&2
    exit 1
fi

if is_enabled; then
    /usr/sbin/chown root:wheel "${PAM_LOCAL}"
    /bin/chmod 0644 "${PAM_LOCAL}"
    echo "enabled -> pam_tid.so ${PAM_LOCAL}"
    echo "Touch ID for sudo is already enabled."
    echo "Test with (clears cached sudo credentials first): sudo -k && sudo -v"
    exit 0
fi

TMP_FILE="$(/usr/bin/mktemp "${PAM_LOCAL}.XXXXXX")"
cleanup() {
    if [ -n "${TMP_FILE}" ] && [ -e "${TMP_FILE}" ]; then
        /bin/rm -f "${TMP_FILE}"
    fi
}
trap cleanup EXIT

if [ -f "${PAM_LOCAL}" ]; then
    {
        printf '%s\n' "${MARKER_COMMENT}"
        printf '%s\n' "${AUTH_LINE}"
        /bin/cat "${PAM_LOCAL}"
    } > "${TMP_FILE}"
else
    {
        printf '%s\n' "# sudo_local: local config file which survives system update and is included for sudo"
        printf '%s\n' "${MARKER_COMMENT}"
        printf '%s\n' "${AUTH_LINE}"
    } > "${TMP_FILE}"
fi

/usr/sbin/chown root:wheel "${TMP_FILE}"
/bin/chmod 0644 "${TMP_FILE}"

if ! /usr/bin/grep -Eq "${PAM_TID_PATTERN}" "${TMP_FILE}"; then
    echo "Failed to add Touch ID configuration to ${PAM_LOCAL}" >&2
    exit 1
fi

/bin/mv -f "${TMP_FILE}" "${PAM_LOCAL}"
TMP_FILE=""

echo "installed -> sudo_local ${PAM_LOCAL}"
echo "Touch ID for sudo has been successfully enabled."
echo "Test with (clears cached sudo credentials first): sudo -k && sudo -v"
