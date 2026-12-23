//
// kern_acm.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "kern_acm.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_disasm.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <string.h>

NativeTouchIDACM gNTIDACM;
NativeTouchIDACM::BiometryValidatorFn NativeTouchIDACM::origBiometryValidator = nullptr;

static const char *kAcmPaths[] {
    "/System/Library/Extensions/AppleCredentialManager.kext/Contents/MacOS/AppleCredentialManager",
};

static KernelPatcher::KextInfo kAcmKextInfo {
    "com.apple.driver.AppleCredentialManager",
    kAcmPaths,
    arrsize(kAcmPaths),
    {true},
    {},
    KernelPatcher::KextInfo::Unloaded,
};

static constexpr size_t kCredEntryStride = 0x30U;
static constexpr size_t kCredAddPermOffset = 0x20U;
static constexpr size_t kEnvMinStride = 0x40U;
static constexpr size_t kEnvMaxStride = 0xC0U;
static constexpr size_t kEnvGetPermOffset = 0x10U;
static constexpr size_t kEnvSetPermOffset = 0x18U;
static constexpr size_t kEnvFirstValidatorOffset = 0x20U;

static constexpr uint32_t kCredTypePasscode = 1U;
static constexpr uint32_t kCredTypeBiometry = 3U;
static constexpr uint32_t kCredTypeContinuity = 9U;
static constexpr uint32_t kCredTypeSecureIntent = 17U;

static constexpr uint32_t kEnvDFRPresent = 5U;
static constexpr uint32_t kEnvBiometryPresent = 6U;
static constexpr uint32_t kEnvBuiltinBiometry = 30U;

static constexpr uint64_t kKernelServiceMask = 0x0800000000000000ULL;
static constexpr uint64_t kTouchIDMask = 0x0000010000000000ULL;

static constexpr uint32_t kACMScopeContext = 1U;
static constexpr uint32_t kACMPropKeybagUUID = 0x064U;
static constexpr uint32_t kACMPropMatchFlags = 0x065U;
static constexpr uint32_t kACMPropIdentityUUID = 0x12cU;
static constexpr uint32_t kACMPropSecondaryIdentityUUID = 0x130U;
static constexpr uint32_t kACMPropDBHash = 0x12dU;
static constexpr uint32_t kACMPropCatacombUUID = 0x12eU;

static constexpr size_t kMaxScanBytes = 0x90U;
static constexpr size_t kMaxInsnBytes = 15U;

struct EnvTableLayout {
    mach_vm_address_t tableAddr {0};
    size_t stride {0};
    size_t validatorOffset {0};
};

static bool inRange(mach_vm_address_t addr, mach_vm_address_t base, size_t size) {
    return size > 0 && addr >= base && addr < base + size;
}

static void formatHex(const uint8_t *data, size_t len, char *out, size_t outSize) {
    static const char kHex[] = "0123456789abcdef";
    size_t pos = 0;
    if (!out || outSize == 0)
        return;
    for (size_t i = 0; i < len && pos + 2 < outSize; ++i) {
        out[pos++] = kHex[(data[i] >> 4) & 0x0FU];
        out[pos++] = kHex[data[i] & 0x0FU];
    }
    out[pos] = '\0';
}

static mach_vm_address_t findInternalCallee(mach_vm_address_t fnAddr, mach_vm_address_t base, size_t size) {
    if (!inRange(fnAddr, base, size))
        return 0;

    size_t off = 0;
    while (off < kMaxScanBytes && fnAddr + off + kMaxInsnBytes <= base + size) {
        hde64s hs {};
        size_t len = Disassembler::hdeDisasm(fnAddr + off, &hs);
        if (len == 0 || (hs.flags & F_ERROR))
            break;
        if (hs.opcode == 0xE8 && len == 5) {
            int32_t rel = static_cast<int32_t>(hs.imm.imm32);
            mach_vm_address_t target = fnAddr + off + len + static_cast<int64_t>(rel);
            if (rel != 0 && inRange(target, base, size))
                return target;
        }
        if (hs.opcode == 0xC3)
            break;
        off += len;
    }
    return 0;
}

static bool isValidCredTable(mach_vm_address_t tableAddr) {
    const auto *base = reinterpret_cast<const uint8_t *>(tableAddr);
    uint32_t t1 = *reinterpret_cast<const uint32_t *>(base + kCredTypePasscode * kCredEntryStride);
    uint32_t t3 = *reinterpret_cast<const uint32_t *>(base + kCredTypeBiometry * kCredEntryStride);
    uint32_t t9 = *reinterpret_cast<const uint32_t *>(base + kCredTypeContinuity * kCredEntryStride);
    uint32_t t17 = *reinterpret_cast<const uint32_t *>(base + kCredTypeSecureIntent * kCredEntryStride);
    uint64_t p3 = *reinterpret_cast<const uint64_t *>(base + kCredTypeBiometry * kCredEntryStride + kCredAddPermOffset);
    return t1 == kCredTypePasscode &&
           t3 == kCredTypeBiometry &&
           t9 == kCredTypeContinuity &&
           t17 == kCredTypeSecureIntent &&
           p3 != 0;
}

static bool probeEnvTable(mach_vm_address_t cand, mach_vm_address_t baseAddr, size_t imageSize, EnvTableLayout &out) {
    const auto *base = reinterpret_cast<const uint8_t *>(cand);
    for (size_t stride = kEnvMinStride; stride <= kEnvMaxStride; stride += sizeof(uint64_t)) {
        const size_t minTableSize = (kEnvBuiltinBiometry + 1U) * stride;
        if (imageSize < minTableSize || cand < baseAddr || cand > baseAddr + imageSize - minTableSize)
            continue;

        uint32_t e1 = *reinterpret_cast<const uint32_t *>(base + 1U * stride);
        uint32_t e2 = *reinterpret_cast<const uint32_t *>(base + 2U * stride);
        uint32_t e5 = *reinterpret_cast<const uint32_t *>(base + kEnvDFRPresent * stride);
        uint32_t e6 = *reinterpret_cast<const uint32_t *>(base + kEnvBiometryPresent * stride);
        uint32_t e30 = *reinterpret_cast<const uint32_t *>(base + kEnvBuiltinBiometry * stride);
        if (e1 != 1U || e2 != 2U || e5 != kEnvDFRPresent || e6 != kEnvBiometryPresent || e30 != kEnvBuiltinBiometry)
            continue;

        uint64_t getPerm6 =
            *reinterpret_cast<const uint64_t *>(base + kEnvBiometryPresent * stride + kEnvGetPermOffset);
        uint64_t setPerm6 =
            *reinterpret_cast<const uint64_t *>(base + kEnvBiometryPresent * stride + kEnvSetPermOffset);
        uint64_t getPerm30 =
            *reinterpret_cast<const uint64_t *>(base + kEnvBuiltinBiometry * stride + kEnvGetPermOffset);
        uint64_t setPerm30 =
            *reinterpret_cast<const uint64_t *>(base + kEnvBuiltinBiometry * stride + kEnvSetPermOffset);
        if (getPerm6 != ~0ULL || setPerm6 == 0 || getPerm30 != ~0ULL || setPerm30 == 0)
            continue;

        size_t hits = 0;
        size_t foundOffset = 0;
        for (size_t vOff = kEnvFirstValidatorOffset; vOff + sizeof(mach_vm_address_t) <= stride;
             vOff += sizeof(uint64_t)) {
            mach_vm_address_t v6 =
                *reinterpret_cast<const mach_vm_address_t *>(base + kEnvBiometryPresent * stride + vOff);
            mach_vm_address_t v30 =
                *reinterpret_cast<const mach_vm_address_t *>(base + kEnvBuiltinBiometry * stride + vOff);
            if (v6 != 0 &&
                v30 != 0 &&
                v6 != v30 &&
                inRange(v6, baseAddr, imageSize) &&
                inRange(v30, baseAddr, imageSize)) {
                foundOffset = vOff;
                hits++;
            }
        }
        if (hits == 1U) {
            out.tableAddr = cand;
            out.stride = stride;
            out.validatorOffset = foundOffset;
            return true;
        }
    }
    return false;
}

static mach_vm_address_t findCredTable(mach_vm_address_t fnAddr, mach_vm_address_t baseAddr, size_t imageSize) {
    const size_t minTableSize = (kCredTypeSecureIntent + 1U) * kCredEntryStride;
    if (!inRange(fnAddr, baseAddr, imageSize) || imageSize < minTableSize)
        return 0;

    size_t off = 0;
    while (off < kMaxScanBytes && fnAddr + off + kMaxInsnBytes <= baseAddr + imageSize) {
        hde64s hs {};
        size_t len = Disassembler::hdeDisasm(fnAddr + off, &hs);
        if (len == 0 || (hs.flags & F_ERROR))
            break;
        if (hs.opcode == 0x8D &&
            (hs.flags & F_MODRM) &&
            (hs.flags & F_DISP32) &&
            hs.modrm_mod == 0 &&
            hs.modrm_rm == 5) {
            int32_t disp = static_cast<int32_t>(hs.disp.disp32);
            mach_vm_address_t cand = fnAddr + off + len + static_cast<int64_t>(disp);
            if ((cand & 7U) == 0 &&
                cand >= baseAddr &&
                cand <= baseAddr + imageSize - minTableSize &&
                isValidCredTable(cand))
                return cand;
        }
        if (hs.opcode == 0xC3)
            break;
        off += len;
    }
    return 0;
}

static bool findEnvTable(mach_vm_address_t fnAddr, mach_vm_address_t baseAddr, size_t imageSize, EnvTableLayout &out) {
    if (!inRange(fnAddr, baseAddr, imageSize))
        return false;

    size_t off = 0;
    while (off < kMaxScanBytes && fnAddr + off + kMaxInsnBytes <= baseAddr + imageSize) {
        hde64s hs {};
        size_t len = Disassembler::hdeDisasm(fnAddr + off, &hs);
        if (len == 0 || (hs.flags & F_ERROR))
            break;
        if (hs.opcode == 0x8D &&
            (hs.flags & F_MODRM) &&
            (hs.flags & F_DISP32) &&
            hs.modrm_mod == 0 &&
            hs.modrm_rm == 5) {
            int32_t disp = static_cast<int32_t>(hs.disp.disp32);
            mach_vm_address_t cand = fnAddr + off + len + static_cast<int64_t>(disp);
            if ((cand & 7U) == 0 && probeEnvTable(cand, baseAddr, imageSize, out))
                return true;
        }
        if (hs.opcode == 0xC3)
            break;
        off += len;
    }
    return false;
}

void NativeTouchIDACM::init() {
    if (!lock)
        lock = IOLockAlloc();
    auto err = lilu.onKextLoad(&kAcmKextInfo, 1, onKextLoad, this);
    if (err != LiluAPI::Error::NoError)
        SYSLOG("acm-ntid", "failed to register ACM kext load callback: %d", err);
    else
        SYSLOG("acm-ntid", "ACM kext load callback registered; waiting for AppleCredentialManager");
}

void NativeTouchIDACM::onKextLoad(
    void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    auto *self = static_cast<NativeTouchIDACM *>(user);
    if (!self) {
        SYSLOG("acm-ntid", "ACM kext load callback without instance");
        return;
    }
    SYSLOG("acm-ntid",
           "AppleCredentialManager load callback: index=%zu addr=0x%llx size=0x%zx",
           index,
           static_cast<unsigned long long>(address),
           size);
    self->processKext(patcher, index, address, size);
}

int32_t NativeTouchIDACM::validateBiometryPresent(
    uint64_t callerPerms, const void *oldVal, size_t oldSize, const void *newVal, size_t newSize) {
    BiometryValidatorFn orig = __atomic_load_n(&origBiometryValidator, __ATOMIC_ACQUIRE);
    if (!orig) {
        SYSLOG("acm-ntid", "validateBiometryPresent called before original validator was captured");
        return -1;
    }
    const uint64_t requestedPerms = callerPerms;
    bool kernelMapped = false;
    // Stock ACM validator still expects kTouchIDMask even after env table allows kKernelServiceMask.
    if (callerPerms == kKernelServiceMask) {
        callerPerms = kTouchIDMask;
        kernelMapped = true;
    }
    const int32_t ret = orig(callerPerms, oldVal, oldSize, newVal, newSize);
    static bool loggedKernelValidation = false;
    if (kernelMapped && !__atomic_exchange_n(&loggedKernelValidation, true, __ATOMIC_RELAXED))
        SYSLOG("acm-ntid", "validateBiometryPresent mapped kKernelServiceMask (0x%llx) -> kTouchIDMask, result=%d",
               static_cast<unsigned long long>(requestedPerms), ret);
    DBGLOG("acm-ntid",
           "validateBiometryPresent perms=0x%llx kernelMapped=%d result=%d",
           static_cast<unsigned long long>(requestedPerms),
           kernelMapped ? 1 : 0,
           ret);
    return ret;
}

bool NativeTouchIDACM::enableBiometryTables(mach_vm_address_t credGetPerms,
                                            mach_vm_address_t envGetEntitlement,
                                            mach_vm_address_t imageBase,
                                            size_t imageSize) {
    mach_vm_address_t credSlotFn = findInternalCallee(credGetPerms, imageBase, imageSize);
    mach_vm_address_t envSlotFn = findInternalCallee(envGetEntitlement, imageBase, imageSize);
    if (!credSlotFn || !envSlotFn) {
        SYSLOG("acm-ntid", "failed to locate ACM lookup helpers");
        return false;
    }

    mach_vm_address_t credTable = findCredTable(credSlotFn, imageBase, imageSize);
    EnvTableLayout env {};
    if (!credTable || !findEnvTable(envSlotFn, imageBase, imageSize, env)) {
        SYSLOG("acm-ntid", "failed to validate ACM metadata tables");
        return false;
    }

    auto *credAddPerm =
        reinterpret_cast<uint64_t *>(credTable + kCredTypeBiometry * kCredEntryStride + kCredAddPermOffset);
    auto *envBioPerm =
        reinterpret_cast<uint64_t *>(env.tableAddr + kEnvBiometryPresent * env.stride + kEnvSetPermOffset);
    auto *envBuiltinPerm =
        reinterpret_cast<uint64_t *>(env.tableAddr + kEnvBuiltinBiometry * env.stride + kEnvSetPermOffset);
    auto *envValidatorSlot =
        reinterpret_cast<BiometryValidatorFn *>(env.tableAddr + kEnvBiometryPresent * env.stride + env.validatorOffset);

    if (*envValidatorSlot == &NativeTouchIDACM::validateBiometryPresent) {
        if (lock) {
            IOLockLock(lock);
            tableEnabled = true;
            IOLockUnlock(lock);
        } else {
            tableEnabled = true;
        }
        SYSLOG("acm-ntid",
               "ACM biometry validator already hooked (credTable=0x%llx envTable=0x%llx envStride=0x%zx valOff=0x%zx)",
               static_cast<unsigned long long>(credTable),
               static_cast<unsigned long long>(env.tableAddr),
               env.stride,
               env.validatorOffset);
        return true;
    }

    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
        SYSLOG("acm-ntid", "failed to acquire write window for ACM table update");
        return false;
    }

    const uint64_t oldCredAddPerm = *credAddPerm;
    const uint64_t oldEnvBioSetPerm = *envBioPerm;
    const uint64_t oldEnvBuiltinSetPerm = *envBuiltinPerm;

    // Save original pointer before swapping hook slot so concurrent callers never read null.
    __atomic_store_n(&origBiometryValidator, *envValidatorSlot, __ATOMIC_RELEASE);
    *credAddPerm |= kKernelServiceMask;
    *envBioPerm |= kKernelServiceMask;
    *envBuiltinPerm |= kKernelServiceMask;
    *envValidatorSlot = &NativeTouchIDACM::validateBiometryPresent;

    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);
    if (lock) {
        IOLockLock(lock);
        tableEnabled = true;
        IOLockUnlock(lock);
    } else {
        tableEnabled = true;
    }
    SYSLOG("acm-ntid",
           "ACM biometry tables enabled: credTable=0x%llx envTable=0x%llx stride=0x%zx valOff=0x%zx "
           "credAdd=0x%llx->0x%llx envBioSet=0x%llx->0x%llx envBuiltinSet=0x%llx->0x%llx",
           static_cast<unsigned long long>(credTable),
           static_cast<unsigned long long>(env.tableAddr),
           env.stride,
           env.validatorOffset,
           static_cast<unsigned long long>(oldCredAddPerm),
           static_cast<unsigned long long>(*credAddPerm),
           static_cast<unsigned long long>(oldEnvBioSetPerm),
           static_cast<unsigned long long>(*envBioPerm),
           static_cast<unsigned long long>(oldEnvBuiltinSetPerm),
           static_cast<unsigned long long>(*envBuiltinPerm));
    return true;
}

void NativeTouchIDACM::processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    if (index != kAcmKextInfo.loadIndex || index == KernelPatcher::KextInfo::Unloaded)
        return;

    if (lock) {
        IOLockLock(lock);
        bool done = tableEnabled;
        IOLockUnlock(lock);
        if (done) {
            DBGLOG("acm-ntid", "ACM kext load callback skipped: tables already enabled");
            return;
        }
    } else if (tableEnabled) {
        DBGLOG("acm-ntid", "ACM kext load callback skipped: tables already enabled");
        return;
    }

    mach_vm_address_t symCredGetPerms = 0;
    mach_vm_address_t symEnvGetEntitlement = 0;
    TransportFn resolvedTransport = nullptr;
    SetBuiltinBiometryFn resolvedSetBuiltin = nullptr;
    SetBiometryAvailabilityFn resolvedSetAvail = nullptr;
    ContextCreateWithExternalFormFn resolvedCtxCreate = nullptr;
    ContextAddCredentialWithScopeFn resolvedCtxAddCred = nullptr;
    ContextDeleteFn resolvedCtxDelete = nullptr;
    CredentialCreateFn resolvedCredCreate = nullptr;
    CredentialSetPropertyFn resolvedCredSetProp = nullptr;
    CredentialDeleteFn resolvedCredDelete = nullptr;

    KernelPatcher::SolveRequest reqs[] {
        {"_Cred_GetPermissions", symCredGetPerms},
        {"_Env_GetRequiredClientEntitlementForSet", symEnvGetEntitlement},
        {"_ACMKernelTransport", resolvedTransport},
        {"_LibCall_ACMSecSetBuiltinBiometry", resolvedSetBuiltin},
        {"_LibCall_ACMSecSetBiometryAvailability", resolvedSetAvail},
        {"_LibCall_ACMContextCreateWithExternalForm", resolvedCtxCreate},
        {"_LibCall_ACMContexAddCredentialWithScope", resolvedCtxAddCred},
        {"_LibCall_ACMContextDelete", resolvedCtxDelete},
        {"_LibCall_ACMCredentialCreate", resolvedCredCreate},
        {"_LibCall_ACMCredentialSetProperty", resolvedCredSetProp},
        {"_LibCall_ACMCredentialDelete", resolvedCredDelete},
    };

    if (!patcher.solveMultiple(index, reqs, address, size)) {
        SYSLOG("acm-ntid", "failed to resolve required ACM symbols");
        return;
    }
    SYSLOG("acm-ntid", "resolved all %zu required ACM symbols", arrsize(reqs));

    if (lock)
        IOLockLock(lock);
    transportFn = resolvedTransport;
    fnSetBuiltinBiometry = resolvedSetBuiltin;
    fnSetBiometryAvailability = resolvedSetAvail;
    fnContextCreateWithExternalForm = resolvedCtxCreate;
    fnContextAddCredentialWithScope = resolvedCtxAddCred;
    fnContextDelete = resolvedCtxDelete;
    fnCredentialCreate = resolvedCredCreate;
    fnCredentialSetProperty = resolvedCredSetProp;
    fnCredentialDelete = resolvedCredDelete;
    symbolsReady = true;
    if (lock)
        IOLockUnlock(lock);
    SYSLOG("acm-ntid", "ACM symbols ready; installing biometry permission hooks");

    if (!enableBiometryTables(symCredGetPerms, symEnvGetEntitlement, address, size)) {
        SYSLOG("acm-ntid", "failed to enable ACM biometry tables");
        return;
    }
    SYSLOG("acm-ntid", "ACM initialization complete (tableEnabled=1 symbolsReady=1)");
}

void NativeTouchIDACM::getStatusSnapshot(
    bool &tableOut, bool &symbolsOut, bool &biometryOut, uint32_t &grantsOut, uint32_t &lastErrOut) const {
    if (!lock) {
        tableOut = tableEnabled;
        symbolsOut = symbolsReady;
        biometryOut = biometryEnabled;
        grantsOut = matchGrantCount;
        lastErrOut = lastError;
        return;
    }
    IOLockLock(lock);
    tableOut = tableEnabled;
    symbolsOut = symbolsReady;
    biometryOut = biometryEnabled;
    grantsOut = matchGrantCount;
    lastErrOut = lastError;
    IOLockUnlock(lock);
}

IOReturn NativeTouchIDACM::setBiometryAvailability(uint8_t biometryType, bool available) {
    if (!lock) {
        SYSLOG("acm-ntid", "setBiometryAvailability(type=%u, avail=%d) failed: lock unavailable",
               biometryType, available ? 1 : 0);
        return kIOReturnNotReady;
    }

    IOLockLock(lock);
    if (!symbolsReady || !tableEnabled) {
        const bool symbols = symbolsReady;
        const bool table = tableEnabled;
        IOLockUnlock(lock);
        SYSLOG("acm-ntid",
               "setBiometryAvailability(type=%u, avail=%d) skipped: symbolsReady=%d tableEnabled=%d",
               biometryType,
               available ? 1 : 0,
               symbols ? 1 : 0,
               table ? 1 : 0);
        return kIOReturnNotReady;
    }
    if (!available && !biometryEnabled) {
        IOLockUnlock(lock);
        DBGLOG("acm-ntid", "setBiometryAvailability(type=%u) already disabled", biometryType);
        return kIOReturnSuccess;
    }

    // 1 selects privileged kernel session UID inside ACMKernelTransport.
    uint8_t transportCtx = 1U;
    int32_t err = 0;
    bool builtinCalled = false;

    if (available && !builtinConfigured) {
        builtinCalled = true;
        err = fnSetBuiltinBiometry(transportFn, &transportCtx, biometryType);
        if (err == 0)
            builtinConfigured = true;
    }

    if (err == 0)
        err = fnSetBiometryAvailability(transportFn, &transportCtx, biometryType, available);

    lastError = static_cast<uint32_t>(err);
    if (err == 0)
        biometryEnabled = available;
    const bool finalEnabled = biometryEnabled;
    const bool finalBuiltin = builtinConfigured;
    IOLockUnlock(lock);

    if (err != 0) {
        SYSLOG("acm-ntid",
               "setBiometryAvailability(type=%u, avail=%d) failed: err=%d builtinCalled=%d builtinConfigured=%d",
               biometryType,
               available ? 1 : 0,
               err,
               builtinCalled ? 1 : 0,
               finalBuiltin ? 1 : 0);
        return kIOReturnError;
    }

    SYSLOG("acm-ntid",
           "setBiometryAvailability ok: type=%u avail=%d builtinCalled=%d builtinConfigured=%d biometryEnabled=%d",
           biometryType,
           available ? 1 : 0,
           builtinCalled ? 1 : 0,
           finalBuiltin ? 1 : 0,
           finalEnabled ? 1 : 0);
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDACM::grantMatchCredential(const NativeTouchIDMatchGrantIn &req) {
    if (!lock) {
        SYSLOG("acm-ntid", "grantMatchCredential failed: lock unavailable");
        return kIOReturnNotReady;
    }
    if (req.acmContextLength == 0 || req.acmContextLength > NTID_MAX_ACM_CONTEXT_LEN) {
        SYSLOG("acm-ntid", "grantMatchCredential invalid acm context length=%u", req.acmContextLength);
        return kIOReturnBadArgument;
    }

    IOLockLock(lock);
    if (!symbolsReady || !tableEnabled) {
        const bool symbols = symbolsReady;
        const bool table = tableEnabled;
        IOLockUnlock(lock);
        SYSLOG("acm-ntid",
               "grantMatchCredential skipped: symbolsReady=%d tableEnabled=%d",
               symbols ? 1 : 0,
               table ? 1 : 0);
        return kIOReturnNotReady;
    }
    uint8_t transportCtx = 1U;
    uint8_t logLevel = 0xFFU;
    const uint32_t flags = req.matchFlags ? req.matchFlags : 5U;
    const char *stage = "contextCreate";

    DBGLOG("acm-ntid", "grantMatchCredential start: ctxLen=%u flags=0x%x", req.acmContextLength, flags);

    // Biometrickitd arms matches with an externalized ACM handle. If the handle has been
    // disposed or AppleCredentialManager transiently fails the query, retry a few times and
    // probe handleExists (command 0x12) directly so failures distinguish a stale handle from
    // a transport error.
    constexpr unsigned kMaxCtxAttempts = 3U;
    void *ctx = nullptr;
    unsigned ctxAttempts = 0;
    int32_t queryRet = 0;
    uint8_t queryFound = 0;
    size_t querySize = 0;
    const auto rawTransport = reinterpret_cast<RawTransportFn>(transportFn);
    for (unsigned attempt = 0; attempt < kMaxCtxAttempts; ++attempt) {
        ctxAttempts = attempt + 1;
        ctx = fnContextCreateWithExternalForm(
            transportFn, &transportCtx, req.acmContext, req.acmContextLength, &logLevel, 0);
        if (ctx)
            break;
        uint8_t queryBuf[8] {};
        size_t qsize = 5;
        queryRet = rawTransport(
            &transportCtx, 0x12, 0, req.acmContext, req.acmContextLength, queryBuf, &qsize);
        queryFound = queryBuf[0];
        querySize = qsize;
        // queryRet == 0 with found == 0 means ACM definitely does not know this handle.
        if (queryRet == 0 && queryFound == 0)
            break;
        if (attempt + 1 < kMaxCtxAttempts)
            IODelay(2000);
    }
    if (!ctx) {
        lastError = 0xFFFFFFFFU;
        IOLockUnlock(lock);
        char hexBuf[NTID_MAX_ACM_CONTEXT_LEN * 2 + 1] {};
        formatHex(req.acmContext, req.acmContextLength, hexBuf, sizeof(hexBuf));
        SYSLOG("acm-ntid",
               "grantMatchCredential failed at %s: ACMContextCreateWithExternalForm returned null "
               "(ctxLen=%u attempts=%u queryRet=%d found=%u querySize=%zu handle=%s)",
               stage,
               req.acmContextLength,
               ctxAttempts,
               queryRet,
               queryFound,
               querySize,
               hexBuf);
        return kIOReturnError;
    }
    DBGLOG("acm-ntid", "ACM context created from external form (ctxLen=%u)", req.acmContextLength);

    void *cred = nullptr;
    stage = "credentialCreate";
    int32_t err = fnCredentialCreate(kCredTypeBiometry, &cred);
    if (err == 0 && cred) {
        stage = "setMatchFlags";
        err = fnCredentialSetProperty(cred, kACMPropMatchFlags, &flags, sizeof(flags));
        if (err == 0) {
            stage = "setIdentityUUID";
            err = fnCredentialSetProperty(cred, kACMPropIdentityUUID, req.identityUUID, NTID_UUID_LEN);
        }
        if (err == 0) {
            stage = "setSecondaryIdentityUUID";
            err = fnCredentialSetProperty(
                cred, kACMPropSecondaryIdentityUUID, req.identityUUID, NTID_UUID_LEN);
        }
        if (err == 0) {
            stage = "setKeybagUUID";
            err = fnCredentialSetProperty(cred, kACMPropKeybagUUID, req.keybagUUID, NTID_UUID_LEN);
        }
        if (err == 0) {
            stage = "setCatacombUUID";
            err = fnCredentialSetProperty(cred, kACMPropCatacombUUID, req.catacombUUID, NTID_UUID_LEN);
        }
        if (err == 0) {
            stage = "setDBHash";
            err = fnCredentialSetProperty(cred, kACMPropDBHash, req.dbHash, NTID_DB_HASH_LEN);
        }
        if (err == 0) {
            stage = "addCredential";
            err = fnContextAddCredentialWithScope(transportFn, &transportCtx, ctx, cred, kACMScopeContext);
        }
    } else if (err == 0) {
        err = -1;
    }

    if (cred)
        fnCredentialDelete(cred);
    fnContextDelete(transportFn, &transportCtx, ctx, 0);

    lastError = static_cast<uint32_t>(err);
    if (err == 0)
        matchGrantCount++;
    const uint32_t grantCount = matchGrantCount;
    IOLockUnlock(lock);

    if (err != 0) {
        SYSLOG("acm-ntid",
               "grantMatchCredential failed at %s: err=%d ctxLen=%u flags=0x%x",
               stage,
               err,
               req.acmContextLength,
               flags);
        return kIOReturnError;
    }

    SYSLOG("acm-ntid",
           "granted biometry credential: count=%u flags=0x%x ctxLen=%u scope=%u",
           grantCount,
           flags,
           req.acmContextLength,
           kACMScopeContext);
    return kIOReturnSuccess;
}
