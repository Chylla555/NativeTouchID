//
// NativeTouchIDSpiUserClient.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "NativeTouchIDSpiUserClient.hpp"

#include <Headers/kern_util.hpp>
#include <string.h>

#include "NativeTouchIDSpiShared.h"

OSDefineMetaClassAndStructors(NativeTouchIDSpiUserClient, IOUserClient)

bool NativeTouchIDSpiUserClient::initWithTask(task_t owningTask,
                                     void *securityID,
                                     UInt32 type,
                                     OSDictionary *properties) {
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties))
        return false;
    if (!owningTask)
        return false;
    if (clientHasPrivilege(owningTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return false;
    if (type == NTID_SPI_USER_CLIENT_TYPE_INFO) {
        readOnly_ = true;
        return true;
    }
    if (type == NTID_SPI_USER_CLIENT_TYPE) {
        readOnly_ = false;
        return true;
    }
    return false;
}

bool NativeTouchIDSpiUserClient::start(IOService *provider) {
    service_ = OSDynamicCast(NativeTouchIDSPI, provider);
    if (!service_)
        return false;
    if (!readOnly_) {
        shared_ = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryKernelUserShared,
                                                        NTID_SPI_SHARED_SIZE,
                                                        4096U);
        if (!shared_) {
            service_ = nullptr;
            return false;
        }
    }
    if (!IOUserClient::start(provider)) {
        if (shared_) {
            shared_->release();
            shared_ = nullptr;
        }
        service_ = nullptr;
        return false;
    }
    if (!readOnly_ && !service_->open(this)) {
        IOUserClient::stop(provider);
        if (shared_) {
            shared_->release();
            shared_ = nullptr;
        }
        service_ = nullptr;
        return false;
    }
    opened_ = true;
    return true;
}

void NativeTouchIDSpiUserClient::stop(IOService *provider) {
    if (opened_ && service_ && !readOnly_) {
        if (service_->isOpen(this))
            service_->close(this);
    }
    opened_ = false;
    readOnly_ = false;
    service_ = nullptr;
    IOUserClient::stop(provider);
}

void NativeTouchIDSpiUserClient::free() {
    if (shared_) {
        shared_->release();
        shared_ = nullptr;
    }
    IOUserClient::free();
}

IOReturn NativeTouchIDSpiUserClient::clientClose() {
    if (opened_ && service_ && !readOnly_) {
        if (service_->isOpen(this))
            service_->close(this);
    }
    opened_ = false;
    readOnly_ = false;
    if (!isInactive())
        terminate();
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDSpiUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    if (readOnly_ || type != 0U || !shared_ || !memory)
        return kIOReturnBadArgument;
    if (options)
        *options = 0;
    shared_->retain();
    *memory = shared_;
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDSpiUserClient::externalMethod(uint32_t selector,
                                           IOExternalMethodArguments *args,
                                           IOExternalMethodDispatch *dispatch,
                                           OSObject *target,
                                           void *reference) {
    static const IOExternalMethodDispatch kMethodDispatch[kNTIDSpiMethodCount] {
        {sDispatchMethod, 0, 0, 0, sizeof(NtidSpiInfo)},
        {sDispatchMethod, 0, sizeof(NtidSpiTransferIn), 0, sizeof(NtidSpiTransferOut)},
        {sDispatchMethod, 0, sizeof(NtidSpiResetIn), 0, 0},
    };

    if (selector >= kNTIDSpiMethodCount)
        return kIOReturnUnsupported;
    dispatch = const_cast<IOExternalMethodDispatch *>(&kMethodDispatch[selector]);
    target = this;
    reference = reinterpret_cast<void *>(static_cast<uintptr_t>(selector));
    return IOUserClient::externalMethod(selector, args, dispatch, target, reference);
}

IOReturn NativeTouchIDSpiUserClient::sDispatchMethod(OSObject *target, void *reference, IOExternalMethodArguments *args) {
    auto *self = OSDynamicCast(NativeTouchIDSpiUserClient, target);
    if (!self || !args)
        return kIOReturnBadArgument;
    return self->dispatchMethod(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(reference)), args);
}

IOReturn NativeTouchIDSpiUserClient::dispatchMethod(uint32_t selector, IOExternalMethodArguments *args) {
    if (!service_ || !opened_)
        return kIOReturnNotOpen;
    if (selector == kNTIDSpiMethodGetInfo) {
        if (!args->structureOutput || args->structureOutputSize < sizeof(NtidSpiInfo))
            return kIOReturnBadArgument;
        auto *out = static_cast<NtidSpiInfo *>(args->structureOutput);
        service_->copyInfo(out);
        args->structureOutputSize = sizeof(NtidSpiInfo);
        return kIOReturnSuccess;
    }
    if (selector == kNTIDSpiMethodTransfer) {
        if (readOnly_ || !shared_)
            return kIOReturnNotPrivileged;
        if (!args->structureInput || args->structureInputSize != sizeof(NtidSpiTransferIn) ||
            !args->structureOutput || args->structureOutputSize < sizeof(NtidSpiTransferOut))
            return kIOReturnBadArgument;
        NtidSpiTransferIn in {};
        memcpy(&in, args->structureInput, sizeof(in));
        if (in.txLength > NTID_SPI_XFER_CAPACITY || in.rxLength > NTID_SPI_XFER_CAPACITY ||
            (in.flags & ~NTID_SPI_XFER_FLAG_NONE) != 0U)
            return kIOReturnBadArgument;

        auto *base = static_cast<uint8_t *>(shared_->getBytesNoCopy());
        if (!base)
            return kIOReturnNoMemory;
        const uint8_t *tx = base + NTID_SPI_TX_OFFSET;
        uint8_t *rx = base + NTID_SPI_RX_OFFSET;

        NtidSpiTransferOut resultOut {};
        resultOut.rxLength = in.rxLength;
        const IOReturn result = service_->transfer(in.txLength ? tx : nullptr,
                                                   in.txLength,
                                                   in.rxLength ? rx : nullptr,
                                                   in.rxLength,
                                                   in.speedHz,
                                                   &resultOut);
        resultOut.rxLength = in.rxLength;
        resultOut.status = static_cast<int32_t>(result);

        auto *out = static_cast<NtidSpiTransferOut *>(args->structureOutput);
        memcpy(out, &resultOut, sizeof(resultOut));
        args->structureOutputSize = sizeof(NtidSpiTransferOut);
        return result;
    }
    if (selector == kNTIDSpiMethodReset) {
        if (readOnly_)
            return kIOReturnNotPrivileged;
        if (!args->structureInput || args->structureInputSize != sizeof(NtidSpiResetIn))
            return kIOReturnBadArgument;
        NtidSpiResetIn in {};
        memcpy(&in, args->structureInput, sizeof(in));
        return service_->resetGpio(in.flags, in.pulseMs);
    }
    return kIOReturnUnsupported;
}
