//
// NativeTouchIDService.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NATIVE_TOUCHID_SERVICE_HPP
#define NATIVE_TOUCHID_SERVICE_HPP

#include <Headers/kern_util.hpp>
#include <IOKit/IOService.h>

/*
 * No-op early IOResources match. Loading NativeTouchID.kext as soon as IOKit
 * is available lets the Lilu plugin register before Lilu closes requests,
 * while the real NativeTouchID service still waits for the IOBSD resource
 * before building the virtual iBridge NCM topology.
 */
class EXPORT NativeTouchIDBootstrap : public IOService {
OSDeclareDefaultStructors(NativeTouchIDBootstrap)
};

class EXPORT NativeTouchID : public IOService {
OSDeclareDefaultStructors(NativeTouchID)

    public : IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

private:
};

#endif
