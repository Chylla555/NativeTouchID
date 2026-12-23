#!/bin/bash
set -euo pipefail

usage() {
    echo "Usage: $0 [debug]" >&2
}

CONFIG="Release"
if [ "$#" -gt 1 ]; then
    usage
    exit 1
fi
if [ "$#" -eq 1 ]; then
    case "$1" in
        debug)
            CONFIG="Debug"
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
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

echo "Building NativeTouchID (${CONFIG})..."
/usr/bin/xcodebuild \
    -project "${ROOT}/NativeTouchID.xcodeproj" \
    -configuration "${CONFIG}" \
    -alltargets \
    -quiet \
    build

for artifact in \
    "build/${CONFIG}/NativeTouchID/NativeTouchID.kext" \
    "build/${CONFIG}/ntidd/ntidd" \
    "build/${CONFIG}/ntidctl/ntidctl" \
    "build/${CONFIG}/sigfm/libsigfm.a"
do
    if [ ! -e "${ROOT}/${artifact}" ]; then
        echo "Build succeeded but missing artifact: ${artifact}" >&2
        exit 1
    fi
done

echo "Build succeeded (${CONFIG}): build/${CONFIG}/"
