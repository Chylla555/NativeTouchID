#!/bin/bash
set -uo pipefail

usage() {
    echo "Usage: $0 [--out <dir>]" >&2
}

OUT=""
while [ "$#" -gt 0 ]; do
    case "$1" in
        --out)
            if [ "$#" -lt 2 ]; then
                usage
                exit 1
            fi
            OUT="$2"
            shift 2
            ;;
        --out=*)
            OUT="${1#--out=}"
            shift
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

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

if [ -z "${OUT}" ]; then
    RUN_DIR="${PWD}/ntid-diag-$(date +%Y%m%d-%H%M%S)"
else
    OUT="${OUT%/}"
    mkdir -p "${OUT}" || exit 1
    RUN_DIR="${OUT}/$(basename "${OUT}")-$(date +%Y%m%d-%H%M%S)"
fi

mkdir -p "${RUN_DIR}" || exit 1
TMP_DIR="${RUN_DIR}/.tmp"
mkdir -p "${TMP_DIR}" || exit 1
trap 'rm -rf "${TMP_DIR}"' EXIT

PRIV_MODE="none"
if [ "$(id -u)" -eq 0 ]; then
    PRIV_MODE="root"
elif /usr/bin/sudo -n true >/dev/null 2>&1; then
    PRIV_MODE="sudo"
fi

capture() {
    local name="$1"
    shift
    "$@" > "${TMP_DIR}/${name}" 2>&1 || true
}

capture_priv() {
    local name="$1"
    shift
    case "${PRIV_MODE}" in
        root)
            "$@" > "${TMP_DIR}/${name}" 2>&1 || true
            ;;
        sudo)
            /usr/bin/sudo -n "$@" > "${TMP_DIR}/${name}" 2>&1 || true
            ;;
        *)
            ;;
    esac
}

publish() {
    local name="$1"
    if [ -s "${TMP_DIR}/${name}" ]; then
        /bin/cp "${TMP_DIR}/${name}" "${RUN_DIR}/${name}"
    fi
}

sha256_file() {
    if [ -f "$1" ]; then
        /usr/bin/shasum -a 256 "$1" 2>/dev/null | /usr/bin/awk '{print $1}'
    fi
}

file_summary() {
    if [ -f "$1" ]; then
        local hash
        hash="$(sha256_file "$1")"
        local meta
        meta="$(/usr/bin/stat -f '%z bytes, mtime %Sm' -t '%Y-%m-%d %H:%M:%S' "$1" 2>/dev/null)"
        printf 'sha256=%s (%s)' "${hash}" "${meta}"
    else
        printf 'missing'
    fi
}

match_status() {
    if [ -z "$1" ] || [ -z "$2" ]; then
        echo "n/a"
    elif [ "$1" = "$2" ]; then
        echo "MATCH"
    else
        echo "MISMATCH"
    fi
}

ioreg_prop() {
    local file="$1"
    local key="$2"
    /usr/bin/grep -m1 "\"${key}\" = " "${file}" 2>/dev/null |
        /usr/bin/sed -E "s/^.*\"${key}\" = //; s/^\"//; s/\"$//"
}

# ---- system ----
{
    /usr/bin/sw_vers
    /usr/bin/uname -a
    /usr/sbin/sysctl -n machdep.cpu.brand_string 2>/dev/null || true
} > "${TMP_DIR}/system.txt"

# ---- ioreg / kext state ----
/usr/sbin/ioreg -l -w0 -r -n SPI0 -c IOPCIDevice > "${TMP_DIR}/ioreg-spi.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -r -c NativeTouchIDSPI > "${TMP_DIR}/ioreg-NativeTouchIDSPI.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -r -c NativeTouchID > "${TMP_DIR}/ioreg-NativeTouchID.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -r -c NativeTouchIDNCM > "${TMP_DIR}/ioreg-NativeTouchIDNCM.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -r -n "Apple T2 Controller" > "${TMP_DIR}/ioreg-AppleT2Controller.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -r -c NativeTouchIDTPM > "${TMP_DIR}/ioreg-NativeTouchIDTPM.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -p IODeviceTree -r -n FPRT > "${TMP_DIR}/ioreg-fprt.txt" 2>/dev/null || true
/usr/sbin/ioreg -l -w0 -p IODeviceTree -n platform > "${TMP_DIR}/ioreg-platform.txt" 2>/dev/null || true

/usr/bin/kmutil showloaded 2>/dev/null |
    /usr/bin/grep -E 'com\.lzhoang2801\.NativeTouchID|as\.vit9696\.Lilu|com\.apple\.driver\.AppleKeyStore|com\.apple\.driver\.AppleCredentialManager' \
    > "${TMP_DIR}/loaded-kexts.txt" || true

# ---- installed files ----
{
    echo "== installed =="
    for f in /usr/local/libexec/ntidd /usr/local/bin/ntidctl /Library/LaunchDaemons/com.lzhoang2801.ntidd.plist; do
        if [ -e "$f" ]; then
            /bin/ls -ln "$f"
            /usr/bin/shasum -a 256 "$f" 2>/dev/null || true
        else
            echo "MISSING $f"
        fi
    done
} > "${TMP_DIR}/installed-files.txt" 2>&1

# ---- launchd / socket / ntidctl ----
/bin/launchctl print system/com.lzhoang2801.ntidd > "${TMP_DIR}/launchctl.raw" 2>&1 || true
/usr/bin/grep -E '(^system/|active count|path =|state =|program =|arguments =|stdout path|stderr path|pid =|runs =|last exit code|Could not find|Operation not permitted)' \
    "${TMP_DIR}/launchctl.raw" | /usr/bin/head -n 80 > "${TMP_DIR}/launchctl.txt" || true

SOCKET_STATE="missing"
if [ -S /var/run/ntid.sock ]; then
    SOCKET_STATE="present"
fi

if [ -x /usr/local/bin/ntidctl ]; then
    if [ "${SOCKET_STATE}" = "present" ]; then
        capture_priv ntidctl-status.txt /usr/local/bin/ntidctl status
        capture_priv ntidctl-sensors.txt /usr/local/bin/ntidctl sensors
        capture_priv ntidctl-tpm.txt /usr/local/bin/ntidctl tpm-status
        capture_priv ntidctl-list.txt /usr/local/bin/ntidctl list
        {
            echo "=== status ==="; cat "${TMP_DIR}/ntidctl-status.txt" 2>/dev/null || true
            echo "=== sensors ==="; cat "${TMP_DIR}/ntidctl-sensors.txt" 2>/dev/null || true
            echo "=== tpm-status ==="; cat "${TMP_DIR}/ntidctl-tpm.txt" 2>/dev/null || true
            echo "=== list ==="; cat "${TMP_DIR}/ntidctl-list.txt" 2>/dev/null || true
        } > "${TMP_DIR}/ntidctl.txt"
    elif [ "${PRIV_MODE}" != "none" ]; then
        capture_priv ntidctl-status-only.txt /usr/local/bin/ntidctl status
    fi
fi

# ---- ntidd standalone probes ----
if [ -x /usr/local/libexec/ntidd ]; then
    capture ntidd-sensors.txt /usr/local/libexec/ntidd --list-sensors
    capture_priv probe-only.txt /usr/local/libexec/ntidd --probe-only --sensor elan7001
fi

# ---- kernel log (Lilu SYSLOG uses IOLog, which is only in the kernel buffer) ----
DMESG_STATE="unavailable (run with sudo)"
if [ "${PRIV_MODE}" != "none" ]; then
    capture_priv dmesg.raw /sbin/dmesg
    if [ -s "${TMP_DIR}/dmesg.raw" ] &&
        ! /usr/bin/grep -q 'Unable to obtain kernel buffer' "${TMP_DIR}/dmesg.raw"; then
        DMESG_STATE="captured"
        # Match only real NativeTouchID kext IOLog prefixes; plain "NativeTouchID"
        # also hits unrelated Sandbox path-denial lines.
        /usr/bin/grep -aE 'NativeTouchID +[A-Za-z0-9_-]+: [@(]' "${TMP_DIR}/dmesg.raw" |
            /usr/bin/sed -E 's/^(\[[^]]*\]: ).*(NativeTouchID +[A-Za-z0-9_-]+: [@(].*)$/\1\2/' |
            /usr/bin/tail -n 400 > "${TMP_DIR}/kernel-dmesg.log" 2>/dev/null || true
        DMESG_LINES="$(/usr/bin/wc -l < "${TMP_DIR}/kernel-dmesg.log" 2>/dev/null | /usr/bin/tr -d ' ')"
        DMESG_LINES="${DMESG_LINES:-0}"
        AKS_LOG_LINES="$(/usr/bin/grep -c 'aks-ntid' "${TMP_DIR}/kernel-dmesg.log" 2>/dev/null || true)"
        AKS_LOG_LINES="${AKS_LOG_LINES:-0}"
        ACM_GRANT_FAILS="$(/usr/bin/grep -c 'grantMatchCredential failed' "${TMP_DIR}/kernel-dmesg.log" 2>/dev/null || true)"
        ACM_GRANT_FAILS="${ACM_GRANT_FAILS:-0}"
    fi
fi

# ---- /var/log/ntidd.log digest ----
LOG_FILE="/var/log/ntidd.log"
LOG_READABLE=0
LOG_TOTAL=0
LOG_SAMPLED=0
LOG_UNIQUE=0
if [ -r "${LOG_FILE}" ]; then
    LOG_READABLE=1
    LOG_TOTAL="$(/usr/bin/wc -l < "${LOG_FILE}" | /usr/bin/tr -d ' ')"
    /usr/bin/tail -n 5000 "${LOG_FILE}" > "${TMP_DIR}/ntidd-log-tail.txt" 2>/dev/null || true
    LOG_SAMPLED="$(/usr/bin/wc -l < "${TMP_DIR}/ntidd-log-tail.txt" | /usr/bin/tr -d ' ')"
    # /var/log/ntidd.log persists across boots; scope diagnostics to the latest daemon run.
    RUN_START_LINE="$(/usr/bin/grep -n -E '^\[ntid\] TPM 2\.0 (present transport=|service not present)|^\[ntid:error\] TPM present' \
        "${TMP_DIR}/ntidd-log-tail.txt" 2>/dev/null | /usr/bin/tail -n 1 | /usr/bin/cut -d: -f1 || true)"
    if [ -n "${RUN_START_LINE}" ]; then
        /usr/bin/tail -n +"${RUN_START_LINE}" "${TMP_DIR}/ntidd-log-tail.txt" > "${TMP_DIR}/ntidd-log-run.txt"
    else
        /bin/cp "${TMP_DIR}/ntidd-log-tail.txt" "${TMP_DIR}/ntidd-log-run.txt"
    fi
    LOG_RUN_LINES="$(/usr/bin/wc -l < "${TMP_DIR}/ntidd-log-run.txt" | /usr/bin/tr -d ' ')"
    /usr/bin/sed -E 's/transfers=[0-9]+ errors=[0-9]+/transfers=N errors=N/g' \
        "${TMP_DIR}/ntidd-log-run.txt" |
        /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn > "${TMP_DIR}/ntidd-log-counts.raw" || true
    LOG_UNIQUE="$(/usr/bin/wc -l < "${TMP_DIR}/ntidd-log-counts.raw" | /usr/bin/tr -d ' ')"
    {
        echo "# source=${LOG_FILE} total_lines=${LOG_TOTAL} current_run_lines=${LOG_RUN_LINES} unique_messages=${LOG_UNIQUE}"
        echo "# count message from latest daemon run (transfers/errors counters normalized)"
        /usr/bin/awk '{count=$1; $1=""; sub(/^ /,""); printf "%6dx %s\n", count, $0}' "${TMP_DIR}/ntidd-log-counts.raw" |
            /usr/bin/head -n 60
    } > "${TMP_DIR}/ntidd-activity.log"
fi

# ---- unified log digest (relevant entries only) ----
/usr/bin/log show --last 30m --style compact --info --predicate \
    'process == "ntidd" OR (process == "kernel" AND (eventMessage CONTAINS[c] "NtidSpi" OR eventMessage CONTAINS[c] "NativeTouchID"))' \
    > "${TMP_DIR}/unified.raw" 2>/dev/null || true

/usr/bin/grep -viE 'AMFI|adhoc|amfid|not valid|kmutil|kernelmanager|Sandbox|xattr|Taskgated|CodeSign|Library Validation|com\.apple\.developer|^Timestamp|^$' \
    "${TMP_DIR}/unified.raw" 2>/dev/null |
    /usr/bin/grep -iE 'NtidSpi|NativeTouchID|ntidd|\[spi\]|\[ntid' > "${TMP_DIR}/unified-filtered.txt" || true

UNIFIED_LINES="$(/usr/bin/wc -l < "${TMP_DIR}/unified-filtered.txt" 2>/dev/null | /usr/bin/tr -d ' ')"
UNIFIED_LINES="${UNIFIED_LINES:-0}"
UNIFIED_UNIQUE=0
if [ "${UNIFIED_LINES}" -gt 0 ]; then
    /usr/bin/sed -E 's/^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9:.]+[[:space:]]+[A-Za-z]+[[:space:]]+[^[:space:]]+[[:space:]]+//' \
        "${TMP_DIR}/unified-filtered.txt" |
        /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn > "${TMP_DIR}/unified-counts.raw" || true
    UNIFIED_UNIQUE="$(/usr/bin/wc -l < "${TMP_DIR}/unified-counts.raw" | /usr/bin/tr -d ' ')"
    {
        echo "# window=last 30m relevant_lines=${UNIFIED_LINES} unique_messages=${UNIFIED_UNIQUE}"
        echo "# count message"
        /usr/bin/awk '{count=$1; $1=""; sub(/^ /,""); printf "%6dx %s\n", count, $0}' "${TMP_DIR}/unified-counts.raw" |
            /usr/bin/head -n 60
    } > "${TMP_DIR}/unified-log-relevant.txt"
fi

# ---- auth/biometry unified log (lock-screen and kernel AKS/ACM/EOS evidence) ----
AUTH_PREDICATE='(process == "kernel" AND (eventMessage CONTAINS[c] "acm-ntid" OR eventMessage CONTAINS[c] "eos-ntid" OR eventMessage CONTAINS[c] "aks-ntid" OR eventMessage CONTAINS[c] "AppleKeyStore" OR eventMessage CONTAINS[c] "AppleCredentialManager" OR eventMessage CONTAINS[c] "ACMTRM")) OR process == "coreauthd" OR process == "loginwindow" OR process == "authd" OR process == "authorizationhost" OR process == "pam_localauthentication" OR process == "pam_aks" OR process == "lastatus" OR process == "SecurityAgent" OR (process == "remoted" AND (eventMessage CONTAINS[c] "iBridge" OR eventMessage CONTAINS[c] "Biometric" OR eventMessage CONTAINS[c] "eos" OR eventMessage CONTAINS[c] "Handshake" OR eventMessage CONTAINS[c] "59602" OR eventMessage CONTAINS[c] "remote_device")) OR (process == "biometrickitd" AND (eventMessage CONTAINS[c] "Bridge" OR eventMessage CONTAINS[c] "Biometric" OR eventMessage CONTAINS[c] "eos" OR eventMessage CONTAINS[c] "remote_device" OR eventMessage CONTAINS[c] "59610")) OR eventMessage CONTAINS[c] "LAVerifySEP" OR eventMessage CONTAINS[c] "verifySEP" OR eventMessage CONTAINS[c] "pam_localauthentication" OR eventMessage CONTAINS[c] "pam_sm_authenticate" OR eventMessage CONTAINS[c] "pam_aks" OR eventMessage CONTAINS[c] "MKBUnlockDevice" OR eventMessage CONTAINS[c] "MKBGetDeviceLockState" OR eventMessage CONTAINS[c] "LWKeybagSupport" OR eventMessage CONTAINS[c] "unlockKeybagForScreenLock" OR eventMessage CONTAINS[c] "Keybag state changed" OR eventMessage CONTAINS[c] "LACPasscodeMKBHelper" OR eventMessage CONTAINS[c] "MKB device unlock"'
/usr/bin/log show --last 30m --style compact --info --predicate "${AUTH_PREDICATE}" \
    > "${TMP_DIR}/unified-auth.raw" 2>/dev/null || true

/usr/bin/grep -vE 'AMFI|adhoc|amfid|not valid|kmutil|kernelmanager|Taskgated|CodeSign|Library Validation|com\.apple\.developer|loginwindow\.logging:TAL|PersistentAppsSupport|ApplicationManager handleCASEvent|launchservices:cas|^Timestamp|^$' \
    "${TMP_DIR}/unified-auth.raw" 2>/dev/null > "${TMP_DIR}/unified-auth.filtered" || true

AUTH_LINES="$(/usr/bin/wc -l < "${TMP_DIR}/unified-auth.filtered" 2>/dev/null | /usr/bin/tr -d ' ')"
AUTH_LINES="${AUTH_LINES:-0}"
AUTH_UNIQUE=0
AUTH_VERIFYSEP_FAIL=0
AUTH_PAM_RETURN9=0
AUTH_PAM_OK=0
AUTH_KEYBAG_UNLOCK=0
if [ "${AUTH_LINES}" -gt 0 ]; then
    /usr/bin/sed -E 's/^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9:.]+[[:space:]]+[A-Za-z]+[[:space:]]+[^[:space:]]+[[:space:]]+//' \
        "${TMP_DIR}/unified-auth.filtered" |
        /usr/bin/sort | /usr/bin/uniq -c | /usr/bin/sort -rn > "${TMP_DIR}/unified-auth-counts.raw" || true
    AUTH_UNIQUE="$(/usr/bin/wc -l < "${TMP_DIR}/unified-auth-counts.raw" | /usr/bin/tr -d ' ')"
    AUTH_VERIFYSEP_FAIL="$(/usr/bin/grep -cE 'verifySEP.*(failed|Error)|Sign failed|LAVerifySEP failed' "${TMP_DIR}/unified-auth.filtered" 2>/dev/null || true)"
    AUTH_PAM_RETURN9="$(/usr/bin/grep -cE 'pam_sm_authenticate returned 9|pam_sm_authenticate.*returned 9' "${TMP_DIR}/unified-auth.filtered" 2>/dev/null || true)"
    AUTH_PAM_OK="$(/usr/bin/grep -cE 'pam_sm_authenticate.*success|pam_sm_authenticate.*returned 0([^0-9]|$)' "${TMP_DIR}/unified-auth.filtered" 2>/dev/null || true)"
    AUTH_KEYBAG_UNLOCK="$(/usr/bin/grep -cE 'Keybag state changed|unlockKeybagForScreenLock|action: unlock, handle:' "${TMP_DIR}/unified-auth.filtered" 2>/dev/null || true)"
    {
        echo "# window=last 30m filtered_lines=${AUTH_LINES} unique_messages=${AUTH_UNIQUE}"
        echo "# verifySEP_failures=${AUTH_VERIFYSEP_FAIL} pam_returned_9=${AUTH_PAM_RETURN9} pam_success=${AUTH_PAM_OK} keybag_unlock_events=${AUTH_KEYBAG_UNLOCK}"
        echo "# timestamped lock-screen, PAM, ACM, AppleKeyStore, and NativeTouchID kernel evidence"
        /usr/bin/tail -n 4000 "${TMP_DIR}/unified-auth.filtered"
    } > "${TMP_DIR}/unified-auth.log"
fi

# ---- parse key values ----
SPI_BAR_PHYS="$(ioreg_prop "${TMP_DIR}/ioreg-NativeTouchIDSPI.txt" BARPhysical)"
SPI_VERSION="$(ioreg_prop "${TMP_DIR}/ioreg-NativeTouchIDSPI.txt" VersionInfo)"
NATIVE_VERSION="$(ioreg_prop "${TMP_DIR}/ioreg-NativeTouchID.txt" VersionInfo)"
SPI_LINE="$(ioreg_prop "${TMP_DIR}/ioreg-spi.txt" IODeviceMemory)"
SPI_POWER="$(ioreg_prop "${TMP_DIR}/ioreg-spi.txt" IOPowerManagement)"
SPI_PCI="$(ioreg_prop "${TMP_DIR}/ioreg-spi.txt" pcidebug)"
COPROCESSOR_VERSION="$(ioreg_prop "${TMP_DIR}/ioreg-platform.txt" apple-coprocessor-version)"
COPROCESSOR_SHIM=""
if [ -s "${TMP_DIR}/kernel-dmesg.log" ]; then
    COPROCESSOR_SHIM="$(/usr/bin/grep -m1 -oE 'live T2 coprocessor spoof active \(0x[0-9a-fA-F]+\)' \
        "${TMP_DIR}/kernel-dmesg.log" 2>/dev/null | /usr/bin/sed -E 's/.*\((0x[0-9a-fA-F]+)\)/\1/' || true)"
fi
AKS_LOCKMASK="$(ioreg_prop "${TMP_DIR}/ioreg-platform.txt" ntid-aks-class9-lockmask)"

if [ -n "${SPI_BAR_PHYS}" ] && [ "${SPI_BAR_PHYS}" -eq "${SPI_BAR_PHYS}" ] 2>/dev/null; then
    SPI_BAR_HEX="$(printf '0x%x' "${SPI_BAR_PHYS}")"
else
    SPI_BAR_HEX="?"
fi

INSTALLED_NTIDD="$(sha256_file /usr/local/libexec/ntidd)"
BUILT_RELEASE_NTIDD="$(sha256_file "${PROJECT_ROOT}/build/Release/ntidd/ntidd")"
BUILT_DEBUG_NTIDD="$(sha256_file "${PROJECT_ROOT}/build/Debug/ntidd/ntidd")"
INSTALLED_CTL="$(sha256_file /usr/local/bin/ntidctl)"
BUILT_RELEASE_CTL="$(sha256_file "${PROJECT_ROOT}/build/Release/ntidctl/ntidctl")"
BUILT_DEBUG_CTL="$(sha256_file "${PROJECT_ROOT}/build/Debug/ntidctl/ntidctl")"

LAUNCH_STATE="$(/usr/bin/grep -m1 -E '^[[:space:]]*state = ' "${TMP_DIR}/launchctl.txt" 2>/dev/null | /usr/bin/sed -E 's/^.*= //')"
LAUNCH_PID="$(/usr/bin/grep -m1 -E '^[[:space:]]*pid = ' "${TMP_DIR}/launchctl.txt" 2>/dev/null | /usr/bin/sed -E 's/^.*= //')"
LAUNCH_RUNS="$(/usr/bin/grep -m1 -E '^[[:space:]]*runs = ' "${TMP_DIR}/launchctl.txt" 2>/dev/null | /usr/bin/sed -E 's/^.*= //')"
LAUNCH_EXIT="$(/usr/bin/grep -m1 -E '^[[:space:]]*last exit code = ' "${TMP_DIR}/launchctl.txt" 2>/dev/null | /usr/bin/sed -E 's/^.*= //')"

if [ -s "${TMP_DIR}/ntidd-log-run.txt" ]; then
    LAST_LOG_ERROR="$(/usr/bin/grep -E '\[ntid:error\]|failed|error|credAdded=0 ' "${TMP_DIR}/ntidd-log-run.txt" 2>/dev/null | /usr/bin/tail -n 1 | /usr/bin/cut -c1-400)"
else
    LAST_LOG_ERROR=""
fi

# ---- summary ----
PROBE_LINES=0
if [ -s "${TMP_DIR}/probe-only.txt" ]; then
    PROBE_LINES="$(/usr/bin/wc -l < "${TMP_DIR}/probe-only.txt" | /usr/bin/tr -d ' ')"
fi

{
    echo "NativeTouchID diagnostics"
    echo "generated=$(date '+%Y-%m-%d %H:%M:%S %z')"
    echo
    echo "== system =="
    cat "${TMP_DIR}/system.txt" 2>/dev/null || true
    echo
    echo "== kexts =="
    cat "${TMP_DIR}/loaded-kexts.txt" 2>/dev/null || true
    echo "NativeTouchID VersionInfo=${NATIVE_VERSION:-?}"
    echo "NativeTouchIDSPI VersionInfo=${SPI_VERSION:-?} BARPhysical=${SPI_BAR_HEX}"
    echo
    echo "== lock-screen spoof =="
    if [ -n "${COPROCESSOR_SHIM}" ]; then
        echo "apple-coprocessor-version=${COPROCESSOR_SHIM} (live shim; physical /efi/platform untouched)"
    else
        echo "apple-coprocessor-version=${COPROCESSOR_VERSION:-missing}"
    fi
    echo "ntid-aks-class9-lockmask=${AKS_LOCKMASK:-missing}"
    echo "kernel_dmesg=${DMESG_STATE} NativeTouchID_lines=${DMESG_LINES:-0} aks-ntid_lines=${AKS_LOG_LINES:-0} acm_grant_failures=${ACM_GRANT_FAILS:-0}"
    echo
    echo "== SPI / FPRT =="
    echo "SPI0 IODeviceMemory=${SPI_LINE:-missing}"
    echo "SPI0 IOPowerManagement=${SPI_POWER:-missing}"
    echo "SPI0 pcidebug=${SPI_PCI:-missing}"
    /usr/bin/grep -m1 -E '"(compatible|name|acpi-path|_ADR|_HID|_UID|device-id)" = ' "${TMP_DIR}/ioreg-fprt.txt" 2>/dev/null || true
    echo
    echo "== installed binaries =="
    echo "ntidd installed: $(file_summary /usr/local/libexec/ntidd)"
    echo "ntidd built Release: $(file_summary "${PROJECT_ROOT}/build/Release/ntidd/ntidd")"
    echo "ntidd built Debug: $(file_summary "${PROJECT_ROOT}/build/Debug/ntidd/ntidd")"
    echo "ntidctl installed: $(file_summary /usr/local/bin/ntidctl)"
    echo "ntidctl built Release: $(file_summary "${PROJECT_ROOT}/build/Release/ntidctl/ntidctl")"
    echo "ntidctl built Debug: $(file_summary "${PROJECT_ROOT}/build/Debug/ntidctl/ntidctl")"
    echo "ntidd installed-vs-Release: $(match_status "${INSTALLED_NTIDD}" "${BUILT_RELEASE_NTIDD}")"
    echo "ntidd installed-vs-Debug: $(match_status "${INSTALLED_NTIDD}" "${BUILT_DEBUG_NTIDD}")"
    echo "ntidctl installed-vs-Release: $(match_status "${INSTALLED_CTL}" "${BUILT_RELEASE_CTL}")"
    echo "ntidctl installed-vs-Debug: $(match_status "${INSTALLED_CTL}" "${BUILT_DEBUG_CTL}")"
    echo
    echo "== daemon =="
    echo "launchd state=${LAUNCH_STATE:-?} pid=${LAUNCH_PID:-?} runs=${LAUNCH_RUNS:-?} last_exit=${LAUNCH_EXIT:-?}"
    echo "socket=${SOCKET_STATE}"
    echo "last_ntidd_error=${LAST_LOG_ERROR:-none}"
    echo "probe_only_snapshot_lines=${PROBE_LINES}"
    echo
    echo "== ntidd log =="
    echo "readable=${LOG_READABLE} total_lines=${LOG_TOTAL} current_run_lines=${LOG_RUN_LINES:-0} sampled_tail=${LOG_SAMPLED} unique_messages=${LOG_UNIQUE}"
    if [ -s "${TMP_DIR}/ntidctl.txt" ]; then
        cat "${TMP_DIR}/ntidctl.txt"
    elif [ -s "${TMP_DIR}/ntidctl-status-only.txt" ]; then
        cat "${TMP_DIR}/ntidctl-status-only.txt"
    fi
    echo
    echo "== unified logs =="
    echo "ntidd/spi relevant_lines=${UNIFIED_LINES:-0} unique_messages=${UNIFIED_UNIQUE:-0}"
    if [ -s "${TMP_DIR}/unified-auth.log" ]; then
        echo "auth/biometry lines=${AUTH_LINES} unique_messages=${AUTH_UNIQUE} verifySEP_failures=${AUTH_VERIFYSEP_FAIL} pam_returned_9=${AUTH_PAM_RETURN9} pam_success=${AUTH_PAM_OK} keybag_unlock_events=${AUTH_KEYBAG_UNLOCK}"
    else
        echo "auth/biometry log: no matching entries in last 30m"
    fi
} > "${TMP_DIR}/summary.txt"

# ---- publish non-empty detail files ----
publish system.txt
publish summary.txt
publish ioreg-spi.txt
publish ioreg-NativeTouchIDSPI.txt
publish ioreg-NativeTouchID.txt
publish ioreg-NativeTouchIDNCM.txt
publish ioreg-AppleT2Controller.txt
publish ioreg-NativeTouchIDTPM.txt
publish ioreg-fprt.txt
publish ioreg-platform.txt
publish loaded-kexts.txt
publish installed-files.txt
publish launchctl.txt
publish ntidd-sensors.txt
publish probe-only.txt
publish ntidctl.txt
publish ntidd-activity.log
publish kernel-dmesg.log
publish unified-log-relevant.txt
publish unified-auth.log

echo "Diagnostics written to ${RUN_DIR}"
