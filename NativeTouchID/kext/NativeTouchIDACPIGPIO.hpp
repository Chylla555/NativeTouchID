//
// NTIDACPIGPIO.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NativeTouchID_ACPI_GPIO_HPP
#define NativeTouchID_ACPI_GPIO_HPP

#include <IOKit/IOLib.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <string.h>

#include "NativeTouchIDACPIResources.hpp"

namespace NTIDACPI {

inline bool resolveGPIOPad(IOACPIPlatformDevice *scope, uint16_t line, UInt32 &padOut) {
    if (!scope)
        return false;
    OSObject *package = nullptr;
    const IOReturn ret = scope->evaluateObject("GPCL", &package);
    auto *groups = OSDynamicCast(OSArray, package);
    bool found = false;
    if (ret == kIOReturnSuccess && groups && groups->getCount() <= 256) {
        for (unsigned i = 0; i < groups->getCount(); ++i) {
            auto *group = OSDynamicCast(OSArray, groups->getObject(i));
            if (!group || group->getCount() < 9)
                continue;
            auto *size = OSDynamicCast(OSNumber, group->getObject(1));
            // GPCL layout: [1] = pin count, [8] = first software GPIO number.
            auto *base = OSDynamicCast(OSNumber, group->getObject(8));
            if (!base || !size || base->unsigned64BitValue() > line || size->unsigned64BitValue() > 32)
                continue;
            const unsigned offset = line - base->unsigned32BitValue();
            if (offset < size->unsigned32BitValue()) {
                if (found) {
                    found = false;
                    break;
                }
                padOut = (i << 16) | offset;
                found = true;
            }
        }
    }
    OSSafeReleaseNULL(package);
    return found;
}

inline bool resolveFallbackResetPin(IOACPIPlatformDevice *scope, const char *fieldName, NtidSpiAcpiInfo &info) {
    if (!scope || !fieldName || !*fieldName)
        return false;
    if (*fieldName == '\\')
        ++fieldName;
    const size_t nameLen = strlen(fieldName);
    if (nameLen == 0 || nameLen > 4)
        return false;
    UInt64 rawPad = 0;
    if (scope->evaluateInteger(fieldName, &rawPad) != kIOReturnSuccess || !rawPad || rawPad >= UINT32_MAX)
        return false;
    auto *pad = OSNumber::withNumber(rawPad, 32);
    if (!pad)
        return false;
    OSObject *args[] {pad};
    UInt32 line = 0;
    UInt32 encoded = 0;
    const IOReturn status = scope->evaluateInteger("GNUM", &line, args, 1);
    pad->release();
    // GNUM uses the low 24 bits, verify round-trip through GPCL to prevent pad aliasing.
    if (status != kIOReturnSuccess ||
        line >= UINT16_MAX ||
        !resolveGPIOPad(scope, static_cast<uint16_t>(line), encoded) ||
        encoded != (rawPad & 0xffffffU))
        return false;
    info.outputPin = static_cast<uint16_t>(line);
    info.resetPad = encoded;
    return true;
}

inline bool canPulseReset(IOACPIPlatformDevice *scope, OSNumber *pad, uint16_t pin) {
    if (!scope || !pad)
        return false;
    OSObject *args[] {pad};
    UInt32 value = 0;
    auto read = [&](const char *method) { return scope->evaluateInteger(method, &value, args, 1) == kIOReturnSuccess; };
    // The pad may still be in firmware/input state after boot; pulseReset() will
    // take host ownership and program it as a GPIO output before toggling it.
    return read("GNUM") && value == pin &&
           read("GPC0") &&
           read("GGOV") &&
           scope->validateObject("SGOV") == kIOReturnSuccess &&
           scope->validateObject("SPC0") == kIOReturnSuccess &&
           scope->validateObject("SHPO") == kIOReturnSuccess &&
           scope->validateObject("GHPO") == kIOReturnSuccess;
}

inline IOReturn writeResetLevel(IOACPIPlatformDevice *scope, OSNumber *pad, uint32_t level) {
    OSNumber *value = OSNumber::withNumber(level, 32);
    if (!value)
        return kIOReturnNoMemory;
    OSObject *args[] {pad, value};
    const IOReturn ret = scope->evaluateObject("SGOV", nullptr, args, 2);
    value->release();
    return ret;
}

inline IOReturn prepareResetPin(IOACPIPlatformDevice *scope, OSNumber *pad, uint16_t pin, bool activeHigh) {
    OSObject *args[] {pad};
    UInt32 value = 0;
    if (scope->evaluateInteger("GNUM", &value, args, 1) != kIOReturnSuccess || value != pin)
        return kIOReturnBadMedia;

    const uint32_t idleLevel = activeHigh ? 0U : 1U;
    IOReturn ret = writeResetLevel(scope, pad, idleLevel);
    if (ret != kIOReturnSuccess)
        return ret;

    OSNumber *owner = OSNumber::withNumber(1U, 32);
    if (!owner)
        return kIOReturnNoMemory;
    OSObject *ownerArgs[] {pad, owner};
    ret = scope->evaluateObject("SHPO", nullptr, ownerArgs, 2);
    owner->release();
    if (ret != kIOReturnSuccess)
        return ret;

    if (scope->evaluateInteger("GPC0", &value, args, 1) != kIOReturnSuccess)
        return kIOReturnIOError;
    // PADCFG0: PMODE=GPIO (0), GPIOTXDIS=0, GPIORXDIS=1, GPIOTXSTATE=idle.
    const uint32_t cfg = (value & ~0x3f01U) | 0x200U | idleLevel;
    OSNumber *cfgValue = OSNumber::withNumber(cfg, 32);
    if (!cfgValue)
        return kIOReturnNoMemory;
    OSObject *cfgArgs[] {pad, cfgValue};
    ret = scope->evaluateObject("SPC0", nullptr, cfgArgs, 2);
    cfgValue->release();
    if (ret != kIOReturnSuccess)
        return ret;

    UInt32 level = 0;
    if (scope->evaluateInteger("GHPO", &value, args, 1) != kIOReturnSuccess || value != 1U)
        return kIOReturnNotReady;
    if (scope->evaluateInteger("GGOV", &level, args, 1) != kIOReturnSuccess || (level & 1U) != idleLevel)
        return kIOReturnNotReady;
    if (scope->evaluateInteger("GPC0", &value, args, 1) != kIOReturnSuccess ||
        (value & 0x3f01U) != (0x200U | idleLevel))
        return kIOReturnIOError;
    return kIOReturnSuccess;
}

inline IOReturn pulseReset(IOACPIPlatformDevice *scope, OSNumber *pad, uint16_t pin, bool activeHigh, uint32_t pulseMs) {
    IOReturn ret = prepareResetPin(scope, pad, pin, activeHigh);
    if (ret != kIOReturnSuccess)
        return ret;

    const uint32_t assertLevel = activeHigh ? 1U : 0U;
    const uint32_t idleLevel = activeHigh ? 0U : 1U;
    ret = writeResetLevel(scope, pad, assertLevel);
    if (ret != kIOReturnSuccess)
        return ret;

    UInt32 level = 0;
    OSObject *args[] {pad};
    const bool asserted = scope->evaluateInteger("GGOV", &level, args, 1) == kIOReturnSuccess &&
                          (level & 1U) == assertLevel;
    IOSleep(pulseMs);
    ret = writeResetLevel(scope, pad, idleLevel);
    if (ret != kIOReturnSuccess || scope->evaluateInteger("GGOV", &level, args, 1) != kIOReturnSuccess ||
        (level & 1U) != idleLevel)
        return kIOReturnIOError;
    return asserted ? kIOReturnSuccess : kIOReturnNotReady;
}

}

#endif
