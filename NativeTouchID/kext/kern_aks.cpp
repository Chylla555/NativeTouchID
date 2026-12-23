//
// kern_aks.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "kern_aks.hpp"

#include <Headers/kern_api.hpp>
#include <Headers/kern_mach.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

#include "kern_eos.hpp"

NativeTouchIDAKS gNTIDAKS;
mach_vm_address_t NativeTouchIDAKS::origUnlockKeybagWithOpts = 0;

static const char *kAksPaths[] {
    "/System/Library/Extensions/AppleKeyStore.kext/Contents/MacOS/AppleKeyStore",
};

static KernelPatcher::KextInfo kAksKextInfo {
    "com.apple.driver.AppleKeyStore",
    kAksPaths,
    arrsize(kAksPaths),
    {true},
    {},
    KernelPatcher::KextInfo::Unloaded,
};

static uint32_t readClassField(mach_vm_address_t table, uint32_t keyClass, uint32_t fieldOffset) {
    uint32_t value = 0;
    memcpy(&value,
           reinterpret_cast<const void *>(table + static_cast<mach_vm_address_t>(keyClass) * 0x10U + fieldOffset),
           sizeof(value));
    return value;
}

static void publishClass9LockMask(uint32_t mask) {
    IORegistryEntry *platform = IORegistryEntry::fromPath("/efi/platform", gIODTPlane);
    if (!platform)
        return;

    OSNumber *value = OSNumber::withNumber(mask, 32);
    if (value) {
        platform->setProperty("ntid-aks-class9-lockmask", value);
        value->release();
    }
    platform->release();
}

void NativeTouchIDAKS::init() {
    if (!lock)
        lock = IOLockAlloc();
    auto err = lilu.onKextLoad(&kAksKextInfo, 1, onKextLoad, this);
    if (err != LiluAPI::Error::NoError)
        SYSLOG("aks-ntid", "failed to register AppleKeyStore kext load callback: %d", err);
    else
        SYSLOG("aks-ntid", "AppleKeyStore kext load callback registered");
}

bool NativeTouchIDAKS::isValidClassProperties(mach_vm_address_t table) const {
    if (!table)
        return false;

    for (uint32_t keyClass = 0; keyClass < kKeyClassCount; keyClass++) {
        if (readClassField(table, keyClass, 0) != keyClass)
            return false;
    }

    // Sanity-check a few stable fields from the class property table so a
    // wrong symbol resolve never makes us patch unrelated kernel data.
    return readClassField(table, 1, 8) == 0x1040U &&
           readClassField(table, 2, 8) == 0x1040U &&
           readClassField(table, kKeyClassBiometryRefKey, 8) == 0U;
}

mach_vm_address_t NativeTouchIDAKS::findClassProperties(mach_vm_address_t base, size_t size) const {
    const size_t tableSize = static_cast<size_t>(kKeyClassCount) * kKeyClassEntryStride;
    if (!base || size < tableSize)
        return 0;

    const mach_vm_address_t end = base + size - tableSize;
    for (mach_vm_address_t addr = (base + 7U) & ~static_cast<mach_vm_address_t>(7U);
         addr <= end;
         addr += 8U) {
        if (isValidClassProperties(addr))
            return addr;
    }
    return 0;
}

bool NativeTouchIDAKS::shouldPatchSoftwareKeybag() const {
    // Even with a T2 coprocessor identity spoof there is no SEP endpoint on
    // this host, so AppleKeyStore must always use the software class-9 path.
    // Do not consult /efi/platform here: the live T2 shim rewrites that
    // property to 0x20000 post-boot, which would otherwise look native.
    (void)gNTIDEOS;
    return true;
}

void NativeTouchIDAKS::onKextLoad(
    void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    auto *self = static_cast<NativeTouchIDAKS *>(user);
    if (!self) {
        SYSLOG("aks-ntid", "AppleKeyStore load callback without instance");
        return;
    }
    SYSLOG("aks-ntid",
           "AppleKeyStore load callback: index=%zu addr=0x%llx size=0x%zx",
           index,
           static_cast<unsigned long long>(address),
           size);
    self->processKext(patcher, index, address, size);
}

void NativeTouchIDAKS::processKext(
    KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    if (index != kAksKextInfo.loadIndex || index == KernelPatcher::KextInfo::Unloaded)
        return;

    if (lock) {
        IOLockLock(lock);
        bool done = patched;
        IOLockUnlock(lock);
        if (done) {
            DBGLOG("aks-ntid", "AppleKeyStore load callback skipped: class table already patched");
            return;
        }
    } else if (patched) {
        DBGLOG("aks-ntid", "AppleKeyStore load callback skipped: class table already patched");
        return;
    }

    if (!shouldPatchSoftwareKeybag()) {
        SYSLOG("aks-ntid", "skipping class-9 lock-mask patch: native coprocessor property already present");
        return;
    }

    mach_vm_address_t table = patcher.solveSymbol(index, "_key_class_properties", address, size);
    if (!table) {
        patcher.clearError();
        table = findClassProperties(address, size);
        if (table)
            SYSLOG("aks-ntid", "resolved class table by pattern scan at 0x%llx",
                   static_cast<unsigned long long>(table));
    }
    if (!table || !isValidClassProperties(table)) {
        SYSLOG("aks-ntid", "failed to locate AppleKeyStore _key_class_properties (addr=0x%llx)",
               static_cast<unsigned long long>(table));
        return;
    }

    if (!installKeybagUnlockHook(patcher, index, address, size))
        SYSLOG("aks-ntid", "keybag unlock hook unavailable; Touch ID match will not unlock keybag");

    auto *lockMask = reinterpret_cast<uint32_t *>(
        table + static_cast<mach_vm_address_t>(kKeyClassBiometryRefKey) * kKeyClassEntryStride +
        kKeyClassLockMaskOffset);
    uint32_t oldMask = *lockMask;
    uint32_t newMask = oldMask | kSoftwareClass9LockMask;
    if (newMask == oldMask) {
        if (lock) {
            IOLockLock(lock);
            patched = true;
            IOLockUnlock(lock);
        } else {
            patched = true;
        }
        publishClass9LockMask(oldMask);
        SYSLOG("aks-ntid", "class-9 lock mask already software-enabled: 0x%x", oldMask);
        return;
    }

    if (MachInfo::setKernelWriting(true, KernelPatcher::kernelWriteLock) != KERN_SUCCESS) {
        SYSLOG("aks-ntid", "failed to acquire write window for AppleKeyStore class table update");
        return;
    }

    oldMask = *lockMask;
    newMask = oldMask | kSoftwareClass9LockMask;
    *reinterpret_cast<volatile uint32_t *>(lockMask) = newMask;

    MachInfo::setKernelWriting(false, KernelPatcher::kernelWriteLock);

    if (lock) {
        IOLockLock(lock);
        patched = true;
        IOLockUnlock(lock);
    } else {
        patched = true;
    }

    publishClass9LockMask(newMask);
    SYSLOG("aks-ntid",
           "enabled class-9 software signing while locked: table=0x%llx oldMask=0x%x newMask=0x%x "
           "(no SEP endpoint in T2 host spoof)",
           static_cast<unsigned long long>(table),
           oldMask,
           newMask);
}

bool NativeTouchIDAKS::installKeybagUnlockHook(
    KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    mach_vm_address_t instanceSymbol = 0;
    mach_vm_address_t transitionSymbol = 0;
    KernelPatcher::SolveRequest reqs[] {
        {"__ZN13AppleKeyStore8instanceE", instanceSymbol},
        {"_device_state_transition_internal", transitionSymbol},
    };
    if (!patcher.solveMultiple(index, reqs, address, size)) {
        SYSLOG("aks-ntid", "failed to resolve AppleKeyStore keybag unlock symbols");
        return false;
    }
    if (!instanceSymbol || !transitionSymbol) {
        SYSLOG("aks-ntid",
               "AppleKeyStore keybag unlock symbols missing: instance=0x%llx transition=0x%llx",
               static_cast<unsigned long long>(instanceSymbol),
               static_cast<unsigned long long>(transitionSymbol));
        return false;
    }

    if (lock)
        IOLockLock(lock);
    aksInstanceSlot = reinterpret_cast<void *>(instanceSymbol);
    fnDeviceStateTransition = reinterpret_cast<DeviceStateTransitionInternalFn>(transitionSymbol);
    if (lock)
        IOLockUnlock(lock);

    KernelPatcher::RouteRequest routes[] {
        {"_unlock_keybag_with_opts",
         &NativeTouchIDAKS::hookUnlockKeybagWithOpts,
         origUnlockKeybagWithOpts},
    };
    if (!patcher.routeMultiple(index, routes, address, size)) {
        SYSLOG("aks-ntid", "failed to route AppleKeyStore _unlock_keybag_with_opts");
        return false;
    }
    if (!origUnlockKeybagWithOpts) {
        SYSLOG("aks-ntid", "AppleKeyStore _unlock_keybag_with_opts trampoline missing");
        return false;
    }

    if (lock)
        IOLockLock(lock);
    keyUnlockReady = true;
    if (lock)
        IOLockUnlock(lock);

    SYSLOG("aks-ntid",
           "keybag unlock hooks ready: instanceSlot=0x%llx transition=0x%llx unlockTrampoline=0x%llx",
           static_cast<unsigned long long>(instanceSymbol),
           static_cast<unsigned long long>(transitionSymbol),
           static_cast<unsigned long long>(origUnlockKeybagWithOpts));
    return true;
}

uint64_t NativeTouchIDAKS::hookUnlockKeybagWithOpts(void *keybag,
                                                    void *parent,
                                                    uint64_t options,
                                                    const void *secret,
                                                    uint64_t secretLen,
                                                    int32_t *status,
                                                    void *derivedKey) {
    auto orig = reinterpret_cast<UnlockKeybagWithOptsFn>(origUnlockKeybagWithOpts);
    if (!orig)
        return ~static_cast<uint64_t>(0);

    const uint64_t ret = orig(keybag, parent, options, secret, secretLen, status, derivedKey);
    // AppleKeyStore returns 0 from this function even when unwrap/policy fails;
    // the actual result is written to status (e.g. -5 for a failed key unwrap).
    // Only cache the derived key from a confirmed successful KDF-based unlock
    // (options bit 0x20 clear), otherwise a failed verification would poison
    // the cached key and break subsequent Touch ID keybag transitions.
    const bool unlockSucceeded = ret == 0 && status && *status == 0;
    if (unlockSucceeded && keybag && derivedKey && (options & 0x20ULL) == 0)
        gNTIDAKS.cacheDerivedKey(keybag, static_cast<const uint8_t *>(derivedKey));
    return ret;
}

void NativeTouchIDAKS::cacheDerivedKey(const void *keybag, const uint8_t key[kKeybagDerivedKeyLen]) {
    if (!keybag || !key)
        return;

    int32_t handle = 0;
    memcpy(&handle, static_cast<const uint8_t *>(keybag) + kKeybagHandleOffset, sizeof(handle));
    if (handle == 0)
        return;

    bool nonZero = false;
    for (size_t i = 0; i < kKeybagDerivedKeyLen; i++) {
        if (key[i] != 0) {
            nonZero = true;
            break;
        }
    }
    if (!nonZero)
        return;

    if (!lock) {
        SYSLOG("aks-ntid", "derived key for keybag handle=%d ignored: lock unavailable", handle);
        return;
    }

    IOLockLock(lock);
    CachedKey *slot = nullptr;
    for (size_t i = 0; i < kCachedKeySlots; i++) {
        if (cachedKeys[i].valid && cachedKeys[i].handle == handle) {
            slot = &cachedKeys[i];
            break;
        }
    }
    if (!slot) {
        for (size_t i = 0; i < kCachedKeySlots; i++) {
            if (!cachedKeys[i].valid) {
                slot = &cachedKeys[i];
                break;
            }
        }
    }
    if (!slot) {
        slot = &cachedKeys[nextCachedKeySlot++ % kCachedKeySlots];
        wipeKey(slot->key, sizeof(slot->key));
    }
    slot->handle = handle;
    slot->valid = true;
    memcpy(slot->key, key, kKeybagDerivedKeyLen);
    IOLockUnlock(lock);

    DBGLOG("aks-ntid", "captured AppleKeyStore derived key for keybag handle=%d", handle);
}

void NativeTouchIDAKS::wipeKey(uint8_t *key, size_t len) const {
    volatile uint8_t *p = key;
    while (len-- > 0)
        *p++ = 0;
}

IOReturn NativeTouchIDAKS::unlockGated(void *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    (void)owner;
    (void)arg1;
    (void)arg2;
    (void)arg3;

    auto *ctx = static_cast<UnlockContext *>(arg0);
    if (!ctx || !gNTIDAKS.fnDeviceStateTransition)
        return kIOReturnNotReady;

    uint64_t flags = 0;
    const int32_t ret = gNTIDAKS.fnDeviceStateTransition(
        nullptr, ctx->handle, 4ULL, 4ULL, ctx->key, kKeybagDerivedKeyLen, &flags, nullptr);
    ctx->transitionRet = ret;
    ctx->flags = flags;
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDAKS::unlockUserKeybag(uint32_t userID) {
    if (userID == 0 || userID == 0xFFFFFFFFU)
        return kIOReturnBadArgument;

    const int32_t handle = -static_cast<int32_t>(userID);
    UnlockContext ctx {};
    ctx.handle = handle;

    if (!lock)
        return kIOReturnNotReady;

    IOLockLock(lock);
    bool found = false;
    for (size_t i = 0; i < kCachedKeySlots; i++) {
        if (cachedKeys[i].valid && cachedKeys[i].handle == handle) {
            memcpy(ctx.key, cachedKeys[i].key, kKeybagDerivedKeyLen);
            found = true;
            break;
        }
    }
    const bool ready = keyUnlockReady && fnDeviceStateTransition && aksInstanceSlot;
    void *instanceSlot = aksInstanceSlot;
    IOLockUnlock(lock);

    if (!found) {
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: no cached derived key for handle=%d",
               userID, handle);
        return kIOReturnNotReady;
    }
    if (!ready) {
        wipeKey(ctx.key, sizeof(ctx.key));
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: keybag hook not ready", userID);
        return kIOReturnNotReady;
    }

    void *instance = *static_cast<void *const *>(instanceSlot);
    if (!instance) {
        wipeKey(ctx.key, sizeof(ctx.key));
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: AppleKeyStore instance is null", userID);
        return kIOReturnNotReady;
    }
    void *gate = *reinterpret_cast<void **>(static_cast<uint8_t *>(instance) + kAksGateOffset);
    if (!gate) {
        wipeKey(ctx.key, sizeof(ctx.key));
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: AppleKeyStore gate is null", userID);
        return kIOReturnNotReady;
    }
    void **vtable = *reinterpret_cast<void ***>(gate);
    if (!vtable) {
        wipeKey(ctx.key, sizeof(ctx.key));
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: AppleKeyStore gate vtable is null", userID);
        return kIOReturnNotReady;
    }
    auto runAction =
        reinterpret_cast<GateRunActionFn>(vtable[kGateRunActionVtableOffset / sizeof(void *)]);
    if (!runAction) {
        wipeKey(ctx.key, sizeof(ctx.key));
        SYSLOG("aks-ntid", "Touch ID keybag unlock skipped for uid=%u: gate runAction is null", userID);
        return kIOReturnNotReady;
    }

    const IOReturn gateRet = runAction(gate, &NativeTouchIDAKS::unlockGated, &ctx, nullptr, nullptr, nullptr);
    wipeKey(ctx.key, sizeof(ctx.key));

    if (gateRet != kIOReturnSuccess) {
        SYSLOG("aks-ntid", "Touch ID keybag unlock failed to enter AKS gate: uid=%u handle=%d ret=0x%x",
               userID, handle, gateRet);
        return kIOReturnError;
    }
    if (ctx.transitionRet != 0) {
        SYSLOG("aks-ntid",
               "Touch ID keybag unlock failed: uid=%u handle=%d transitionRet=%d flags=0x%llx",
               userID,
               handle,
               ctx.transitionRet,
               static_cast<unsigned long long>(ctx.flags));
        return kIOReturnError;
    }

    SYSLOG("aks-ntid", "Touch ID keybag unlock succeeded: uid=%u handle=%d state=AuxUnlocked flags=0x%llx",
           userID, handle, static_cast<unsigned long long>(ctx.flags));
    return kIOReturnSuccess;
}
