//
// NativeTouchIDSpiUserClient.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NATIVE_TOUCHID_SPI_USER_CLIENT_HPP
#define NATIVE_TOUCHID_SPI_USER_CLIENT_HPP

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>

#include "NativeTouchIDSPI.hpp"

class NativeTouchIDSpiUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeTouchIDSpiUserClient)

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

private:
    static IOReturn sDispatchMethod(OSObject *target, void *reference, IOExternalMethodArguments *args);
    IOReturn dispatchMethod(uint32_t selector, IOExternalMethodArguments *args);

    NativeTouchIDSPI *service_ {nullptr};
    IOBufferMemoryDescriptor *shared_ {nullptr};
    bool opened_ {false};
    bool readOnly_ {false};
};

#endif
