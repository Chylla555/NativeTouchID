//
// NativeTouchIDUserClient.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "NativeTouchIDUserClient.hpp"

#include <Headers/kern_util.hpp>
#include <string.h>

#include "NativeTouchIDShared.h"
#include "NativeTouchIDTPM.hpp"
#include "kern_acm.hpp"
#include "kern_aks.hpp"
#include "kern_eos.hpp"

OSDefineMetaClassAndStructors(NativeTouchIDUserClient, IOUserClient)

static NativeTouchIDTPM *findTPMService() {
    OSDictionary *match = IOService::serviceMatching("NativeTouchIDTPM");
    if (!match)
        return nullptr;
    IOService *svc = IOService::copyMatchingService(match);
    match->release();
    if (!svc)
        return nullptr;
    auto *tpm = OSDynamicCast(NativeTouchIDTPM, svc);
    if (!tpm) {
        svc->release();
        return nullptr;
    }
    return tpm;
}

    bool NativeTouchIDUserClient::initWithTask(task_t owningTask,
                                               void *securityID,
                                               UInt32 type,
                                               OSDictionary *properties) {
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties))
        return false;
    if (!owningTask)
        return false;
    if (clientHasPrivilege(owningTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return false;
    return type == NTID_USER_CLIENT_TYPE;
}

void NativeTouchIDUserClient::cleanupOwnedResources() {
    if (clientLock)
        IOLockLock(clientLock);
    if (ownsBridgeNub) {
        (void)gNTIDEOS.unpublishBridgeNub();
        ownsBridgeNub = false;
    }
    if (ownsBiometryAvailability) {
        (void)gNTIDACM.setBiometryAvailability(activeBiometryType, false);
        ownsBiometryAvailability = false;
    }
    if (clientLock)
        IOLockUnlock(clientLock);
}

bool NativeTouchIDUserClient::start(IOService *provider) {
    owner = OSDynamicCast(NativeTouchID, provider);
    if (!owner)
        return false;
    clientLock = IOLockAlloc();
    if (!clientLock) {
        owner = nullptr;
        return false;
    }
    if (!IOUserClient::start(provider)) {
        IOLockFree(clientLock);
        clientLock = nullptr;
        owner = nullptr;
        return false;
    }
    if (!owner->open(this)) {
        IOUserClient::stop(provider);
        IOLockFree(clientLock);
        clientLock = nullptr;
        owner = nullptr;
        return false;
    }
    return true;
}

void NativeTouchIDUserClient::stop(IOService *provider) {
    cleanupOwnedResources();
    if (clientLock) {
        IOLockLock(clientLock);
        NativeTouchID *svc = owner;
        owner = nullptr;
        if (svc && svc->isOpen(this))
            svc->close(this);
        IOLockUnlock(clientLock);
    } else {
        if (owner && owner->isOpen(this))
            owner->close(this);
        owner = nullptr;
    }
    IOUserClient::stop(provider);
}

void NativeTouchIDUserClient::free() {
    if (clientLock) {
        IOLockFree(clientLock);
        clientLock = nullptr;
    }
    IOUserClient::free();
}

IOReturn NativeTouchIDUserClient::clientClose() {
    cleanupOwnedResources();
    if (clientLock) {
        IOLockLock(clientLock);
        if (owner && owner->isOpen(this))
            owner->close(this);
        IOLockUnlock(clientLock);
    }
    if (!isInactive())
        terminate();
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDUserClient::externalMethod(uint32_t selector,
                                                 IOExternalMethodArguments *args,
                                                 IOExternalMethodDispatch *dispatch,
                                                 OSObject *target,
                                                 void *reference) {
    static const IOExternalMethodDispatch kMethodDispatch[kNTIDMethodCount] {
        {sDispatchMethod, 0, 0, 0, sizeof(NativeTouchIDStatusOut)},
        {sDispatchMethod, 0, sizeof(NativeTouchIDAvailabilityIn), 0, 0},
        {sDispatchMethod, 0, sizeof(NativeTouchIDMatchGrantIn), 0, 0},
        {sDispatchMethod, 0, sizeof(NativeTouchIDEOSBridgeIn), 0, 0},
        {sDispatchMethod, 0, 0, 0, 0},
        {sDispatchMethod, 0, 0, 0, sizeof(NativeTouchIDTPMInfoOut)},
        {sDispatchMethod, 0, sizeof(NativeTouchIDTPMXferIo), 0, sizeof(NativeTouchIDTPMXferIo)},
    };

    if (selector >= kNTIDMethodCount)
        return kIOReturnUnsupported;
    dispatch = const_cast<IOExternalMethodDispatch *>(&kMethodDispatch[selector]);
    target = this;
    reference = reinterpret_cast<void *>(static_cast<uintptr_t>(selector));
    return IOUserClient::externalMethod(selector, args, dispatch, target, reference);
}

IOReturn NativeTouchIDUserClient::sDispatchMethod(OSObject *target, void *reference, IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(NativeTouchIDUserClient, target);
    if (!self || !args)
        return kIOReturnBadArgument;
    return self->dispatchMethod(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(reference)), args);
}

IOReturn NativeTouchIDUserClient::handleGetStatus(IOExternalMethodArguments *args) {
    if (!args->structureOutput || args->structureOutputSize < sizeof(NativeTouchIDStatusOut))
        return kIOReturnBadArgument;

    auto *out = static_cast<NativeTouchIDStatusOut *>(args->structureOutput);
    memset(out, 0, sizeof(*out));
    bool acmPatched = false;
    bool acmSymbols = false;
    bool bioEnabled = false;
    uint32_t grantCount = 0;
    uint32_t acmErr = 0;
    gNTIDACM.getStatusSnapshot(acmPatched, acmSymbols, bioEnabled, grantCount, acmErr);

    out->abiVersion = NTID_ABI_VERSION;
    out->flags = 0;
    if (acmPatched)
        out->flags |= kNTIDStatusACMPatched;
    if (acmSymbols)
        out->flags |= kNTIDStatusACMSymbolsReady;
    if (bioEnabled)
        out->flags |= kNTIDStatusBiometryEnabled;
    if (gNTIDEOS.isCoprocessorPropertySet())
        out->flags |= kNTIDStatusEOSPropertySet;
    if (gNTIDEOS.isNubPublished())
        out->flags |= kNTIDStatusEOSNubPublished;

    NativeTouchIDTPM *tpm = findTPMService();
    if (tpm) {
        NativeTouchIDTPMInfoOut tinfo {};
        if (tpm->queryInfo(&tinfo) == kIOReturnSuccess && tinfo.present) {
            out->flags |= kNTIDStatusTPMPresent;
            out->tpmPresent = 1;
            out->tpmDidVid = tinfo.didVid;
            out->tpmTxCount = tinfo.txCount;
        }
        tpm->release();
    }

    out->matchGrantCount = grantCount;
    out->lastAcmError = acmErr;
    gNTIDEOS.copyBridgeInterface(out->bridgeInterface, sizeof(out->bridgeInterface));
    args->structureOutputSize = sizeof(NativeTouchIDStatusOut);
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDUserClient::dispatchMethod(uint32_t selector, IOExternalMethodArguments *args) {
    if (selector == kNTIDMethodGetStatus)
        return handleGetStatus(args);
    if (!clientLock)
        return kIOReturnBadArgument;

    IOLockLock(clientLock);
    NativeTouchID *svc = owner;
    if (!svc || !svc->isOpen(this)) {
        IOLockUnlock(clientLock);
        return kIOReturnNotOpen;
    }

    IOReturn ret = kIOReturnUnsupported;
    switch (selector) {
    case kNTIDMethodSetAvailability: {
        if (!args->structureInput || args->structureInputSize != sizeof(NativeTouchIDAvailabilityIn)) {
            ret = kIOReturnBadArgument;
            break;
        }
        const auto *in = static_cast<const NativeTouchIDAvailabilityIn *>(args->structureInput);
        uint8_t bioType = in->biometryType ? static_cast<uint8_t>(in->biometryType) : 1U;
        bool avail = in->available != 0;
        ret = gNTIDACM.setBiometryAvailability(bioType, avail);
        if (ret == kIOReturnSuccess) {
            ownsBiometryAvailability = avail;
            if (avail)
                activeBiometryType = bioType;
        }
        break;
    }
    case kNTIDMethodGrantMatchCredential: {
        if (!args->structureInput || args->structureInputSize != sizeof(NativeTouchIDMatchGrantIn)) {
            ret = kIOReturnBadArgument;
            break;
        }
        const auto *in = static_cast<const NativeTouchIDMatchGrantIn *>(args->structureInput);
        ret = gNTIDACM.grantMatchCredential(*in);
        IOReturn unlockRet = gNTIDAKS.unlockUserKeybag(in->userID);
        if (unlockRet != kIOReturnSuccess)
            SYSLOG("ntid-uc",
                   "keybag unlock for uid=%u failed: ret=0x%x (acmRet=0x%x)",
                   in->userID,
                   unlockRet,
                   ret);
        break;
    }
    case kNTIDMethodPublishEOSBridge: {
        if (!args->structureInput || args->structureInputSize != sizeof(NativeTouchIDEOSBridgeIn)) {
            ret = kIOReturnBadArgument;
            break;
        }
        const auto *in = static_cast<const NativeTouchIDEOSBridgeIn *>(args->structureInput);
        ret = gNTIDEOS.publishBridgeNub(svc, *in);
        if (ret == kIOReturnSuccess)
            ownsBridgeNub = true;
        break;
    }
    case kNTIDMethodUnpublishEOSBridge:
        ret = gNTIDEOS.unpublishBridgeNub();
        if (ret == kIOReturnSuccess)
            ownsBridgeNub = false;
        break;
    case kNTIDMethodGetTPMInfo: {
        if (!args->structureOutput || args->structureOutputSize < sizeof(NativeTouchIDTPMInfoOut)) {
            ret = kIOReturnBadArgument;
            break;
        }
        auto *out = static_cast<NativeTouchIDTPMInfoOut *>(args->structureOutput);
        memset(out, 0, sizeof(*out));
        NativeTouchIDTPM *tpm = findTPMService();
        if (tpm) {
            ret = tpm->queryInfo(out);
            tpm->release();
        } else {
            ret = kIOReturnSuccess; /* present remains 0 */
        }
        args->structureOutputSize = sizeof(NativeTouchIDTPMInfoOut);
        break;
    }
    case kNTIDMethodTPMTransceive: {
        if (!args->structureInput || args->structureInputSize != sizeof(NativeTouchIDTPMXferIo) ||
            !args->structureOutput || args->structureOutputSize < sizeof(NativeTouchIDTPMXferIo)) {
            ret = kIOReturnBadArgument;
            break;
        }
        auto *out = static_cast<NativeTouchIDTPMXferIo *>(args->structureOutput);
        memset(out, 0, sizeof(*out));
        NativeTouchIDTPM *tpm = findTPMService();
        if (!tpm) {
            out->status = -19;
            ret = kIOReturnNotFound;
            break;
        }
        ret = tpm->transceive(static_cast<const NativeTouchIDTPMXferIo *>(args->structureInput), out);
        tpm->release();
        args->structureOutputSize = sizeof(NativeTouchIDTPMXferIo);
        break;
    }
    default:
        break;
    }

    IOLockUnlock(clientLock);
    return ret;
}
