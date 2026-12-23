//
// kern_aks.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef KERN_AKS_HPP
#define KERN_AKS_HPP

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOReturn.h>
#include <stdint.h>

class NativeTouchIDAKS {
public:
    void init();

    // Transition the matched user's keybag to AuxUnlocked using the derived
    // key captured from AppleKeyStore's own successful password unlock path.
    IOReturn unlockUserKeybag(uint32_t userID);

private:
    static constexpr uint32_t kKeyClassCount = 21U;
    static constexpr uint32_t kKeyClassEntryStride = 0x10U;
    static constexpr uint32_t kKeyClassLockMaskOffset = 0x4U;
    static constexpr uint32_t kKeyClassBiometryRefKey = 9U;
    // Keep the derived class-9 key usable while the user keybag is locked.
    // Stock AppleKeyStore uses SEP hardware for class-9 signing and masks the
    // software keyring copy with 0x0; our T2 spoof has no SEP endpoint.
    static constexpr uint32_t kSoftwareClass9LockMask = 0x3U;
    static constexpr size_t kKeybagDerivedKeyLen = 32U;
    static constexpr size_t kCachedKeySlots = 32U;
    // AppleKeyStore keybag and singleton layout offsets on macOS 26 (Tahoe).
    static constexpr size_t kKeybagHandleOffset = 0x214U;
    static constexpr size_t kAksGateOffset = 0x81A8U;
    static constexpr size_t kGateRunActionVtableOffset = 0x1C8U;

    struct CachedKey {
        int32_t handle {0};
        bool valid {false};
        uint8_t key[kKeybagDerivedKeyLen] {};
    };

    struct UnlockContext {
        int32_t handle {0};
        uint8_t key[kKeybagDerivedKeyLen] {};
        int32_t transitionRet {0};
        uint64_t flags {0};
    };

    using UnlockKeybagWithOptsFn = uint64_t (*)(void *keybag,
                                                void *parent,
                                                uint64_t options,
                                                const void *secret,
                                                uint64_t secretLen,
                                                int32_t *status,
                                                void *derivedKey);
    using DeviceStateTransitionInternalFn = int32_t (*)(void *aks,
                                                        int32_t handle,
                                                        uint64_t action,
                                                        uint64_t options,
                                                        const void *secret,
                                                        uint64_t secretLen,
                                                        uint64_t *flags,
                                                        void *deadline);
    using GateActionFn = IOReturn (*)(void *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    using GateRunActionFn = IOReturn (*)(void *gate, GateActionFn action, void *arg0, void *arg1, void *arg2, void *arg3);

    static void onKextLoad(void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
    void processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
    mach_vm_address_t findClassProperties(mach_vm_address_t base, size_t size) const;
    bool isValidClassProperties(mach_vm_address_t table) const;
    bool shouldPatchSoftwareKeybag() const;
    bool installKeybagUnlockHook(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
    static uint64_t hookUnlockKeybagWithOpts(void *keybag,
                                             void *parent,
                                             uint64_t options,
                                             const void *secret,
                                             uint64_t secretLen,
                                             int32_t *status,
                                             void *derivedKey);
    static IOReturn unlockGated(void *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    void cacheDerivedKey(const void *keybag, const uint8_t key[kKeybagDerivedKeyLen]);
    void wipeKey(uint8_t *key, size_t len) const;

    static mach_vm_address_t origUnlockKeybagWithOpts;

    IOLock *lock {nullptr};
    bool patched {false};
    bool keyUnlockReady {false};
    DeviceStateTransitionInternalFn fnDeviceStateTransition {nullptr};
    void *aksInstanceSlot {nullptr};
    CachedKey cachedKeys[kCachedKeySlots] {};
    uint32_t nextCachedKeySlot {0};
};

extern NativeTouchIDAKS gNTIDAKS;

#endif
