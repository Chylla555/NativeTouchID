//
// kern_acm.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef KERN_ACM_HPP
#define KERN_ACM_HPP

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOReturn.h>
#include <stdint.h>

#include "NativeTouchIDShared.h"

class NativeTouchIDACM {
public:
    void init();

    IOReturn setBiometryAvailability(uint8_t biometryType, bool available);
    IOReturn grantMatchCredential(const NativeTouchIDMatchGrantIn &req);

    void getStatusSnapshot(
        bool &tableOut, bool &symbolsOut, bool &biometryOut, uint32_t &grantsOut, uint32_t &lastErrOut) const;

private:
    using TransportFn = void *;
    using RawTransportFn = int32_t (*)(void *, uint8_t, uint32_t, const void *, size_t, void *, size_t *);
    using SetBuiltinBiometryFn = int32_t (*)(TransportFn, void *, uint8_t);
    using SetBiometryAvailabilityFn = int32_t (*)(TransportFn, void *, uint8_t, bool);
    using ContextCreateWithExternalFormFn = void *(*)(TransportFn, void *, const void *, size_t, uint8_t *, uint32_t);
    using ContextAddCredentialWithScopeFn = int32_t (*)(TransportFn, void *, void *, void *, uint32_t);
    using ContextDeleteFn = int32_t (*)(TransportFn, void *, void *, uint8_t);
    using CredentialCreateFn = int32_t (*)(uint32_t, void **);
    using CredentialSetPropertyFn = int32_t (*)(void *, uint32_t, const void *, size_t);
    using CredentialDeleteFn = void (*)(void *);
    using BiometryValidatorFn = int32_t (*)(uint64_t, const void *, size_t, const void *, size_t);

    static void onKextLoad(void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
    void processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
    bool enableBiometryTables(mach_vm_address_t credGetPerms,
                              mach_vm_address_t envGetEntitlement,
                              mach_vm_address_t imageBase,
                              size_t imageSize);
    static int32_t validateBiometryPresent(
        uint64_t callerPerms, const void *oldVal, size_t oldSize, const void *newVal, size_t newSize);

    IOLock *lock {nullptr};
    TransportFn transportFn {nullptr};
    SetBuiltinBiometryFn fnSetBuiltinBiometry {nullptr};
    SetBiometryAvailabilityFn fnSetBiometryAvailability {nullptr};
    ContextCreateWithExternalFormFn fnContextCreateWithExternalForm {nullptr};
    ContextAddCredentialWithScopeFn fnContextAddCredentialWithScope {nullptr};
    ContextDeleteFn fnContextDelete {nullptr};
    CredentialCreateFn fnCredentialCreate {nullptr};
    CredentialSetPropertyFn fnCredentialSetProperty {nullptr};
    CredentialDeleteFn fnCredentialDelete {nullptr};

    static BiometryValidatorFn origBiometryValidator;

    bool tableEnabled {false};
    bool symbolsReady {false};
    bool builtinConfigured {false};
    bool biometryEnabled {false};
    uint32_t matchGrantCount {0};
    uint32_t lastError {0};
};

extern NativeTouchIDACM gNTIDACM;

#endif
