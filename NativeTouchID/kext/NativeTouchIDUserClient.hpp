//
// NativeTouchIDUserClient.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NATIVE_TOUCHID_USER_CLIENT_HPP
#define NATIVE_TOUCHID_USER_CLIENT_HPP

#include <IOKit/IOLocks.h>
#include <IOKit/IOUserClient.h>

#include "NativeTouchIDService.hpp"

class NativeTouchIDUserClient : public IOUserClient {
OSDeclareDefaultStructors(NativeTouchIDUserClient)

    public : bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

private:
    static IOReturn sDispatchMethod(OSObject *target, void *reference, IOExternalMethodArguments *args);
    IOReturn dispatchMethod(uint32_t selector, IOExternalMethodArguments *args);
    IOReturn handleGetStatus(IOExternalMethodArguments *args);
    void cleanupOwnedResources();

    NativeTouchID *owner {nullptr};
    IOLock *clientLock {nullptr};
    bool ownsBridgeNub {false};
    bool ownsBiometryAvailability {false};
    uint8_t activeBiometryType {1U};
};

#endif
